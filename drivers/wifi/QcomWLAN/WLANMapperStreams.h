// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../../bus/QcomSMMU/HardwareContext.h"

namespace WLAN::MapperStreams {
using namespace QcomPower;
constexpr unsigned StreamGroups = 14;
constexpr uint32_t MatchBase = 0x800, RouteBase = 0xc00;
constexpr uint32_t ValidStream = 1u << 31, UnmatchedFault = 1u << 10;
constexpr uint32_t BypassStream = 1u << 16, FaultStream = 2u << 16;
constexpr uint32_t StreamType = 3u << 16, StreamRoute = StreamType | 0xff;

// The ANOC2 IDR0 checked by WLANMapper advertises 13-bit stream IDs.
inline bool matchesSID(uint32_t match, uint16_t sid) {
    return (match & ValidStream) && !((match ^ sid) & 0x1fff & ~(match >> 16));
}

inline bool isBypassWrite(uint32_t offset, uint32_t value) {
    return offset >= RouteBase && offset < RouteBase + 4 * StreamGroups &&
        (value & StreamType) == BypassStream;
}

template<class IO>
Status verifyIsolated(IO &io, const SMMU::Stream (&streams)[2], unsigned bank, uint32_t control) {
    if (control == UINT32_MAX || !(control & UnmatchedFault) || io.read(0) != control) return NotReady;
    for (unsigned slot = 0; slot < StreamGroups; ++slot) {
        const auto match = io.read(MatchBase + 4 * slot), route = io.read(RouteBase + 4 * slot);
        if (match == UINT32_MAX || route == UINT32_MAX) return Failed;
        for (const auto &stream : streams) {
            if (slot == stream.slot) {
                if (match && match != stream.id && match != (ValidStream | stream.id)) return Denied;
                if ((route & StreamType) != FaultStream) return Busy;
            } else if (matchesSID(match,stream.id)) {
                return Denied;
            }
        }
        if ((match & ValidStream) && (route & StreamRoute) == bank) return Denied;
    }
    return io.read(0) == control ? OK : Stale;
}

template<class IO>
Status verifyUnmatched(IO &io, const SMMU::Stream &stream, uint32_t control) {
    const auto observedControl = io.read(0);
    if (observedControl == UINT32_MAX || observedControl != control || !(observedControl & UnmatchedFault))
        return io.noteFailure("block-unmatched-policy",Denied,0,control,observedControl);
    for (unsigned slot = 0; slot < StreamGroups; ++slot) {
        const auto offset = MatchBase + 4 * slot;
        const auto match = io.read(offset);
        if (match == UINT32_MAX) return io.noteFailure("block-stream-read",Failed,offset,0,match);
        if (slot == stream.slot && match && match != stream.id)
            return io.noteFailure("block-stream-invalid",Denied,offset,stream.id,match);
        if (matchesSID(match,stream.id))
            return io.noteFailure("block-stream-alias",Denied,offset,0,match);
    }
    const auto offset = MatchBase + 4 * stream.slot;
    const auto observedMatch = io.read(offset);
    if (observedMatch && observedMatch != stream.id)
        return io.noteFailure("block-stream-invalid",Denied,offset,stream.id,observedMatch);
    const auto currentControl = io.read(0);
    if (currentControl != control)
        return io.noteFailure("block-unmatched-policy",Denied,0,control,currentControl);
    return OK;
}

template<class IO>
Status block(IO &io, const SMMU::Stream &stream, unsigned bank, uint32_t control, uint32_t resetRoute) {
    const auto matchOffset = MatchBase + 4 * stream.slot;
    const auto routeOffset = RouteBase + 4 * stream.slot;
    if ((resetRoute & StreamType) != FaultStream) return Invalid;
    const auto match = io.read(matchOffset);
    const auto route = io.read(routeOffset);
    if (route == UINT32_MAX)
        return io.noteFailure("block-stream-read",Failed,routeOffset,resetRoute,route);
    if (match && match != stream.id && match != (ValidStream | stream.id))
        return io.noteFailure("block-stream-match",Denied,matchOffset,ValidStream | stream.id,match);
    if ((route & StreamRoute) == (resetRoute & StreamRoute)) return OK;
    if ((route & StreamRoute) != bank && (route & StreamType) != FaultStream)
        return io.noteFailure("block-stream-owner",Denied,routeOffset,bank,route);

    const auto expected = (route & ~StreamRoute) | (resetRoute & StreamRoute);
    io.write(routeOffset,expected);
    io.barrier();
    auto observed = io.read(routeOffset);
    if ((observed & StreamRoute) == (expected & StreamRoute)) return OK;
    if (observed != route)
        return io.noteFailure("block-stream-fault",Failed,routeOffset,expected,observed);

    // Qualcomm firmware can ignore FAULT writes and translate a BYPASS
    // command to FAULT. Disable the match and prove that these requests
    // fault as unmatched before probing the encoding on this slot.
    const auto currentMatch = io.read(matchOffset);
    if (currentMatch != match)
        return io.noteFailure("block-stream-match",Denied,matchOffset,match,currentMatch);
    if (match & ValidStream) {
        io.write(matchOffset,stream.id);
        io.barrier();
    }
    auto status = verifyUnmatched(io,stream,control);
    if (status != OK) return status;
    const auto current = io.read(routeOffset);
    if (current != route)
        return io.noteFailure("block-stream-owner",Denied,routeOffset,route,current);
    io.writeProbe(routeOffset,(route & ~StreamRoute) | BypassStream | 0xff);
    io.barrier();
    observed = io.read(routeOffset);
    status = verifyUnmatched(io,stream,control);
    // A true BYPASS readback stays unmatched. Attempt to restore the
    // previous route, and retain the root and buffers on any failure.
    if ((observed & StreamType) == BypassStream) {
        const auto actualMatch = io.read(matchOffset);
        if (!actualMatch || actualMatch == stream.id || actualMatch == (ValidStream | stream.id)) {
            io.write(routeOffset,route);
            io.barrier();
        }
    }
    if (status != OK) return status;
    if ((observed & StreamRoute) == (expected & StreamRoute)) return OK;
    return io.noteFailure("block-stream-fault",Failed,routeOffset,expected,observed);
}
}
