// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace GMEMBenchmarkGeometry {
// Pixel-aligned rectangles leave half a pixel of margin at every tested
// sample center. Sparse coverage is independent of tile dimensions.
inline bool make(unsigned width,unsigned height,bool sparse,std::vector<float> &out) {
    out.clear();
    if(!width || width>1088 || !height || height>1920)return false;
    if(!sparse){out={-1,-1,0,1,3,-1,0,1,-1,3,0,1};return true;}
    out.reserve(((width+63)/64)*((height+63)/64)*24);
    auto vertex=[&](unsigned x,unsigned y) {
        out.insert(out.end(),{2*float(x)/float(width)-1,1-2*float(y)/float(height),0,1});
    };
    for(unsigned y=0;y<height;y+=64)for(unsigned x=0;x<width;x+=64) {
        const unsigned x0=x+8,y0=y+8,x1=std::min(x+24,width),y1=std::min(y+24,height);
        if(x0>=x1 || y0>=y1)continue;
        vertex(x0,y0);vertex(x1,y0);vertex(x1,y1);
        vertex(x0,y0);vertex(x1,y1);vertex(x0,y1);
    }
    return true;
}
inline bool covered(unsigned x,unsigned y,unsigned width,unsigned height,bool sparse) {
    return x<width && y<height && (!sparse || (x%64>=8 && x%64<24 && y%64>=8 && y%64<24));
}
}
