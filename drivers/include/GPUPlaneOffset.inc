/*
 * Copyright (c) 2023 Valve Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// Shared native/AOT arithmetic for the A540 RB plane layout.
// Inputs: uint x,y,cpp,pitch; output: uint result. Callers validate geometry.
// Hardware configuration: RB_MODE_CNTL0x44/TPL1_MODE_CNTL0x544, highestbank15.
// The first bank XOR applies only to cpp>=4; the top UBWC1-level XOR is absent.
{
    const uint tileWidth=cpp<=2u?32u:64u/cpp,tileHeight=cpp==1u?8u:4u;
    const uint blockX=x/tileWidth,blockY=y/tileHeight,stride=pitch*tileHeight/256u;
    uint bank=0u;const uint shift=cpp==1u?1u:0u;
    if((stride&((1u<<(5u+shift))-1u))==0u)bank|=4u;
    if((stride&((1u<<(6u+shift))-1u))==0u)bank|=8u;
    const uint xMask=(((blockX&1u)*7u)^(cpp<16u?(blockX&2u):0u)^((blockX>>1u)<<3u))<<8u;
    const uint yMask=((((blockY&1u)*6u)^(((blockY>>1u)&1u)*3u))<<8u)|((blockY&bank)<<12u);
    const uint localX=x%tileWidth,localY=y%tileHeight;
    const uint pixelOffset=(localX&1u)|((localY&1u)<<1u)|((localX&2u)<<1u)|((localY&2u)<<2u)|((localX&28u)<<2u)|((localY&4u)<<5u);
    result=(xMask^yMask)+(blockY>>2u)*(stride/2u)*2048u+pixelOffset*cpp;
    if(cpp>=4u && (stride&15u)==0u)result^=(((blockX>>1u)^(blockY>>1u))&1u)<<13u;
}
