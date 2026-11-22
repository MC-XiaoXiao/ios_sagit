// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "AdrenoMMU.h"
#include <GPUDiagnostics.h>
namespace Adreno {
// Only the private-job allocator uses this pool. The enclosing mapper holds
// its lock and supplies reusable=true only after real completion, deselection
// and old-ASID TLBSYNC. Retained kernel tables never enter this cache.
template<class API,unsigned Capacity=64> class RetiredTablePageCache {
    API &api;
    MMUTablePage pages[Capacity]{};
    unsigned count_=0;
    bool fault_=false;
public:
    uint64_t hits=0,allocations=0,validationFailures=0;
    explicit RetiredTablePageCache(API &operations):api(operations){}
    unsigned count() const{return count_;}
    bool faulted() const{return fault_;}
    MMUStatus allocate(MMUTablePage &out,bool enabled) {
        out={};if(fault_)return Failed;
        if(enabled && count_) {
            // Recheck the owning descriptor, physical segment and CPU view.
            // A failed entry stays owned by this faulted pool, never freed.
            if(!api.validate(pages[count_-1])) {
                fault_=true;GPU::Diagnostics::add(validationFailures);return Failed;
            }
            out=pages[--count_];pages[count_]={};GPU::Diagnostics::add(hits);return OK;
        }
        auto status=api.allocate(out);if(status==OK)GPU::Diagnostics::add(allocations);return status;
    }
    void release(MMUTablePage &page,bool reusable) {
        if(reusable && !fault_ && count_<Capacity) {pages[count_++]=page;page={};}
        else api.release(page,true);
    }
    // Entries entered this pool only after completion, deselection and old
    // ASID TLBSYNC. Trimming needs no halt of unrelated active address spaces.
    // Validate the entire selected batch before releasing any owner, then
    // recheck mapper health before each descriptor release. A partial drain
    // reports exactly the owners dropped before a later health failure.
    template<typename Ready> MMUStatus trim(unsigned budget,Ready ready,unsigned &released) {
        released=0;if(fault_)return Busy;
        const unsigned selected=budget<count_?budget:count_;
        for(unsigned i=0;i<selected;++i)if(!api.validate(pages[count_-1-i])) {
            fault_=true;GPU::Diagnostics::add(validationFailures);return Failed;
        }
        for(unsigned i=0;i<selected;++i) {
            if(!ready())return Busy;
            api.release(pages[--count_],true);++released;
        }
        return OK;
    }
    MMUStatus drain(bool isolated) {
        if(!isolated || fault_)return Busy;
        for(unsigned i=0;i<count_;++i)if(!api.validate(pages[i])) {
            fault_=true;GPU::Diagnostics::add(validationFailures);return Failed;
        }
        while(count_)api.release(pages[--count_],true);
        return OK;
    }
};
// The mapper lock protects these borrowed owner identities. Their enclosing
// queue keeps each object alive; destruction/reuse must erase its exact record
// before the owner can disappear. This is accounting, never mapping authority.
// Admission requires the caller's completed/deselected/TLBSYNC proof. Pressure
// validates the whole selected batch before dropping any retired hierarchy.
template<class Owner,unsigned PageLimit> class RetiredContextRootCache {
    static_assert(PageLimit>0,"nonempty retired context cache bound");
    struct Record {Owner *owner=nullptr;unsigned pages=0;} roots[PageLimit]{};
    unsigned count_=0,pages_=0;
    bool fault_=false;
public:
    unsigned count() const{return count_;}
    unsigned pages() const{return pages_;}
    bool faulted() const{return fault_;}
    bool contains(const Owner *owner,unsigned pages) const {
        for(unsigned i=0;i<count_;++i)if(roots[i].owner==owner)return roots[i].pages==pages;
        return false;
    }
    bool insert(Owner *owner,unsigned pages) {
        if(fault_ || !owner || !pages || count_==PageLimit || pages>PageLimit-pages_)return false;
        for(unsigned i=0;i<count_;++i)if(roots[i].owner==owner)return false;
        roots[count_++]={owner,pages};pages_+=pages;return true;
    }
    bool erase(const Owner *owner,unsigned pages) {
        if(fault_)return false;
        for(unsigned i=0;i<count_;++i)if(roots[i].owner==owner && roots[i].pages==pages) {
            pages_-=pages;roots[i]=roots[--count_];roots[count_]={};return true;
        }
        fault_=true;return false;
    }
    template<class Validate,class Ready,class Release>
    MMUStatus trim(unsigned budget,Validate validate,Ready ready,Release release,unsigned &owners,unsigned &pages) {
        owners=pages=0;if(fault_)return Busy;
        const unsigned selected=budget<count_?budget:count_;
        for(unsigned i=0;i<selected;++i) {
            const auto &r=roots[count_-1-i];
            if(!validate(r.owner,r.pages)){fault_=true;return Failed;}
        }
        for(unsigned i=0;i<selected;++i) {
            if(!ready())return Busy;
            const auto r=roots[count_-1];
            if(!release(r.owner,r.pages)){fault_=true;return Failed;}
            roots[--count_]={};pages_-=r.pages;++owners;pages+=r.pages;
        }
        return OK;
    }
};
// A private AArch64 stage-1 tree. Every published version contains only the
// current job's prepared buffers and explicitly selected global mappings.
// Publication seals it until the enclosing mapper proves DMA retirement and
// old-ASID invalidation. A retired context may then reauthorize a new version.
struct JobPageTableUpdate {
    uint64_t keptLeaves=0,changedLeaves=0,revokedLeaves=0,publishedPages=0;
};
template<class API,unsigned Capacity=128> class JobPageTables {
    API &api;
    GPU::Diagnostics::AddressSpaces::Trace *trace=nullptr;
    MMUTablePage pages[Capacity]{};
    unsigned count=0,level0=0,inputBits=0,outputBits=0,asid=0,leaves=0,authorized=0;
    bool sealed=false,fault=false,updating=false;
    uint8_t levels[Capacity]{};
    bool dirty[Capacity]{};
    uint64_t touched[Capacity][8]{};
    // Trusted CP-only leaves retain both privilege and write permission across
    // retirement. Neither AP bit may silently change before reauthorization.
    uint64_t cpReadOnly[Capacity][8]{};
    uint64_t cpReadWrite[Capacity][8]{};
    JobPageTableUpdate work{};
    static constexpr uint64_t Address=0x0000fffffffff000ULL;
    static unsigned shift(unsigned level) { return 39-9*level; }
    bool physical(uint64_t pa) const { return pa && !(pa&4095) && pa<(1ULL<<outputBits); }
    MMUStatus allocate(unsigned &index,unsigned level) {
        if (count==Capacity) return NotReady;
        MMUTablePage page{};MMUStatus status;
        {GPU::Diagnostics::AddressSpaces::Span timing(trace,GPU::Diagnostics::AddressSpaces::Allocate);status=api.allocate(page);}
        if (status!=OK) return status;
        if (!page.owner || !page.entries || !physical(page.physical) || (reinterpret_cast<uintptr_t>(page.entries)&7)) {
            api.release(page,true);return Failed;
        }
        for (unsigned i=0;i<count;++i) if (pages[i].physical==page.physical) {
            pages[count++]=page;fault=true;return Failed;
        }
        {GPU::Diagnostics::AddressSpaces::Span timing(trace,GPU::Diagnostics::AddressSpaces::Zero);
            for (unsigned i=0;i<512;++i) page.entries[i]=0;}
        index=count;pages[count]=page;levels[count]=uint8_t(level);dirty[count]=true;
        for(auto &word:touched[count])word=0;
        for(auto &word:cpReadOnly[count])word=0;
        for(auto &word:cpReadWrite[count])word=0;
        ++count;return OK;
    }
    MMUStatus locate(uint64_t address,bool create,volatile uint64_t *&out,unsigned *leafTable=nullptr) {
        out=nullptr;unsigned page=0;
        for (unsigned level=level0;level<=3;++level) {
            auto &entry=pages[page].entries[(address>>shift(level))&511];
            if (level==3) { out=&entry;if(leafTable)*leafTable=page;return OK; }
            uint64_t value=entry;
            if (!value) {
                if (!create) return NotReady;
                unsigned child=0;auto status=allocate(child,level+1);if (status!=OK) return status;
                api.barrier();entry=pages[child].physical|3;dirty[page]=true;page=child;
            } else {
                if ((value&~Address)!=3) {fault=true;return Failed;}
                unsigned child=0;while (child<count && pages[child].physical!=(value&Address)) ++child;
                // Every table is privately owned; never follow an inherited
                // descriptor or accept a cycle back to an ancestor.
                if (child>=count || child<=page) {fault=true;return Failed;}
                page=child;
            }
        }
        return Failed;
    }
public:
    explicit JobPageTables(API &operations,GPU::Diagnostics::AddressSpaces::Trace *timing=nullptr):api(operations),trace(timing) {}
    bool faulted() const { return fault; }
    bool published() const { return sealed; }
    unsigned tableCount() const { return count; }
    unsigned mappedPages() const { return leaves; }
    unsigned authorizedPages() const { return authorized; }
    const JobPageTableUpdate &updateWork() const { return work; }
    uint64_t ttbr() const { return count ? pages[0].physical|(uint64_t(asid)<<48) : 0; }
    MMUStatus initialize(unsigned in,unsigned out,unsigned identifier) {
        if (count || inputBits) return Busy;
        if (in<32 || in>40 || (out!=32 && out!=36 && out!=40) || identifier>65535) return Invalid;
        inputBits=in;outputBits=out;asid=identifier;level0=in>39?0:1;
        work={};unsigned root=0;return allocate(root,level0);
    }
    // The enclosing mapper supplies both proofs only after deselection and
    // completed old-ASID TLBSYNC. This method never makes an active tree mutable.
    MMUStatus beginUpdate(unsigned identifier,bool dmaRetired,bool asidInvalidated) {
        if(!count || fault)return NotReady;
        if(!sealed || !dmaRetired || !asidInvalidated)return Busy;
        if(identifier>65535)return Invalid;
        uint8_t parents[Capacity]{};unsigned actualLeaves=0;
        constexpr uint64_t attributes=3|(1ULL<<6)|(2ULL<<8)|(1ULL<<10)|(1ULL<<11)|(3ULL<<53);
        for(unsigned i=0;i<count;++i) {
            if(!api.validate(pages[i]) || levels[i]<level0 || levels[i]>3){fault=true;return Failed;}
            for(unsigned j=0;j<512;++j) {
                const auto value=pages[i].entries[j];
                const auto mask=uint64_t(1)<<(j&63);
                const bool ro=levels[i]==3 && (cpReadOnly[i][j/64]&mask);
                const bool rw=levels[i]==3 && (cpReadWrite[i][j/64]&mask);
                if(ro && rw){fault=true;return Failed;}
                const bool cp=ro || rw;
                if(!value){if(cp){fault=true;return Failed;}continue;}
                if(levels[i]==3) {
                    const auto expected=cp ? (attributes&~(1ULL<<6))|(ro?1ULL<<7:0) : attributes;
                    const auto allowed=cp ? Address : Address|(1ULL<<7);
                    if((value&~allowed)!=expected || !physical(value&Address)) {
                        fault=true;return Failed;
                    }
                    ++actualLeaves;
                } else {
                    if((value&~Address)!=3){fault=true;return Failed;}
                    unsigned child=0;while(child<count && pages[child].physical!=(value&Address))++child;
                    if(child>=count || child<=i || levels[child]!=levels[i]+1 || parents[child]++) {
                        fault=true;return Failed;
                    }
                }
            }
        }
        if(levels[0]!=level0 || parents[0] || actualLeaves!=leaves){fault=true;return Failed;}
        for(unsigned i=1;i<count;++i)if(parents[i]!=1){fault=true;return Failed;}
        for(unsigned i=0;i<count;++i){dirty[i]=false;for(auto &word:touched[i])word=0;}
        asid=identifier;sealed=false;updating=true;authorized=0;work={};return OK;
    }
    // Resource mappings have no route to select a privileged permission. The
    // separate entry points are reserved for trusted CP state records.
    template<class Source> MMUStatus map(uint64_t address,unsigned n,Source &source,unsigned access) {
        return mapLeaves(address,n,source,access,false);
    }
    template<class Source> MMUStatus mapCPReadOnly(uint64_t address,unsigned n,Source &source) {
        return mapLeaves(address,n,source,1,true);
    }
    template<class Source> MMUStatus mapCPReadWrite(uint64_t address,unsigned n,Source &source) {
        return mapLeaves(address,n,source,3,true);
    }
private:
    template<class Source> MMUStatus mapLeaves(uint64_t address,unsigned n,Source &source,unsigned access,bool cp) {
        if (!count || fault) return NotReady;
        if (sealed) return Busy;
        const uint64_t end=1ULL<<inputBits;
        if (!n || n>4096 || (address&4095) || address<0x1000000 || address>=end ||
            uint64_t(n)*4096>end-address || !access || (access&~3u)) return Invalid;
        volatile uint64_t *entry=nullptr;unsigned leafTable=0;
        for (unsigned i=0;i<n;++i) {
            uint64_t pa=0;MMUStatus status;
            {GPU::Diagnostics::AddressSpaces::Span timing(trace,GPU::Diagnostics::AddressSpaces::Source);status=source.page(i,pa);}
            if (status!=OK || !physical(pa)) return status==OK?Invalid:status;
            const uint64_t va=address+uint64_t(i)*4096;
            // This unpublished tree is private to this serialized builder.
            // Walk once per L3 table, then visit each actual leaf in order.
            // Source pages belong to the held, validated DMA mapping. Every
            // private leaf still checks its PA, access and duplicate mappings.
            if(!entry || !(va&0x1fffff)) {
                status=locate(va,true,entry,&leafTable);
                if(status!=OK)return status;
            } else ++entry;
            const uint64_t descriptor=pa|3|(cp?0:1ULL<<6)|(2ULL<<8)|(1ULL<<10)|(1ULL<<11)|(3ULL<<53)|
                ((access&2)?0:1ULL<<7); // Normal-NC, AF/nG, OSH, XN; CP-only or unprivileged
            const auto index=unsigned((va>>12)&511);const uint64_t mask=uint64_t(1)<<(index&63);
            auto &seen=touched[leafTable][index/64];
            // A second binding in this job must agree, including permissions.
            // Only untouched descriptors from the retired job may be replaced.
            if(*entry && *entry!=descriptor && (!updating || (seen&mask)))return Denied;
            if(!(seen&mask)) {
                if(*entry==descriptor)++work.keptLeaves;
                else {if(!*entry)++leaves;*entry=descriptor;dirty[leafTable]=true;++work.changedLeaves;}
                if(cp && !(access&2))cpReadOnly[leafTable][index/64]|=mask;
                else cpReadOnly[leafTable][index/64]&=~mask;
                if(cp && (access&2))cpReadWrite[leafTable][index/64]|=mask;
                else cpReadWrite[leafTable][index/64]&=~mask;
                seen|=mask;++authorized;
            }
        }
        return OK;
    }
public:
    MMUStatus publish() {
        if (!count || fault) return NotReady;
        if (sealed) return Busy;
        // CPU writes can be cached while the SMMU walker is not coherent.
        // Publish changed/new pages to PoC; unchanged pages were validated at
        // reopen and retain the prior publication. Children precede parents.
        if(updating)for(unsigned i=0;i<count;++i)if(levels[i]==3)for(unsigned j=0;j<512;++j) {
            if(pages[i].entries[j] && !(touched[i][j/64]&(uint64_t(1)<<(j&63)))) {
                pages[i].entries[j]=0;cpReadOnly[i][j/64]&=~(uint64_t(1)<<(j&63));
                cpReadWrite[i][j/64]&=~(uint64_t(1)<<(j&63));
                dirty[i]=true;--leaves;++work.revokedLeaves;
            }
        }
        if(leaves!=authorized){fault=true;return Failed;}
        api.barrier();
        for(unsigned i=count;i--;)if(dirty[i]) {
            const auto status=api.publish(pages[i]);
            if(status!=OK){fault=true;return status;}
            ++work.publishedPages;dirty[i]=false;
        }
        api.barrier();sealed=true;updating=false;return OK;
    }
    MMUStatus translate(uint64_t address,uint64_t &physicalAddress) {
        physicalAddress=0;if (!count || fault || address>=(1ULL<<inputBits)) return NotReady;
        volatile uint64_t *entry=nullptr;unsigned leafTable=0;auto status=locate(address,false,entry,&leafTable);
        const auto index=unsigned((address>>12)&511);
        if (status!=OK || !entry || !*entry) return status==OK?NotReady:status;
        if(updating && !(touched[leafTable][index/64]&(uint64_t(1)<<(index&63))))return NotReady;
        if ((*entry&3)!=3 || !physical(*entry&Address)) return Failed;
        physicalAddress=(*entry&Address)|(address&4095);return OK;
    }
    // Fault reporting must leave a published hierarchy untouched.
    bool faultPageMapped(uint64_t address) const {
        if(!sealed || !count || address>=(1ULL<<inputBits))return false;
        unsigned page=0;
        for(unsigned level=level0;level<=3;++level) {
            const uint64_t entry=pages[page].entries[(address>>shift(level))&511];
            if((entry&3)!=3)return false;
            if(level==3)return physical(entry&Address);
            unsigned child=page+1;
            while(child<count && pages[child].physical!=(entry&Address))++child;
            if(child==count || levels[child]!=level+1)return false;
            page=child;
        }
        return false;
    }
    // Read-only owner/physical validation for a completed retained hierarchy.
    // Pressure uses this for every selected root before freeing the first one.
    bool validateRetiredPages() {
        if(fault || !count || !sealed || updating)return false;
        for(unsigned i=0;i<count;++i)if(!physical(pages[i].physical) || !api.validate(pages[i])) {
            fault=true;return false;
        }
        return true;
    }
    MMUStatus destroy(bool dmaRetired) {
        if (fault || (sealed && !dmaRetired)) return Busy;
        for (unsigned i=count;i--;) api.release(pages[i],true);
        count=leaves=authorized=inputBits=outputBits=asid=level0=0;sealed=updating=false;work={};return OK;
    }
};
struct PageTableContext {
    uint64_t job=0,kernel=0;
    bool valid() const {
        constexpr uint64_t physicalMask=0x000000fffffff000ULL;
        return job && kernel && !(job&4095) && !(kernel&4095) &&
            !(job&~(physicalMask|0xffff000000000000ULL)) &&
            !(kernel&~(physicalMask|0xffff000000000000ULL)) &&
            (job&physicalMask) && (kernel&physicalMask) &&
            (job&physicalMask)!=(kernel&physicalMask) && (job>>48)!=(kernel>>48);
    }
};
}
