// SPDX-License-Identifier: MIT
struct CopyParameters {
    uint width;
    uint height;
    uint cpp;
    uint flags;
    uint sourcePitch;
    uint destinationPitch;
    uint sourceX;
    uint sourceY;
    uint destinationX;
    uint destinationY;
    uint sourceByteOffset;
    uint destinationByteOffset;
    uint columns;
    uint threads;
    uint reserved0;
    uint reserved1;
};
