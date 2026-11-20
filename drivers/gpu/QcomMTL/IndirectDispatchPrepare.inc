// SPDX-License-Identifier: BSD-2-Clause
    uint x = arguments[0], y = arguments[1], z = arguments[2];
    record[20] = 0u;
    if (x == 0u || y == 0u || z == 0u) return;
    if (x > limits.maxGroupsX || y > limits.maxGroupsYZ || z > limits.maxGroupsYZ) {
        record[21] = 1u;
        return;
    }
    // x*y fits uint32 after the per-axis check. Split its product with z
    // into base-65536 terms so oversized grids cannot wrap into range.
    uint xy = x * y;
    uint low = (xy & 65535u) * z;
    uint high = (xy >> 16u) * z;
    if (low > limits.maxTotalGroups || high > ((limits.maxTotalGroups - low) >> 16u)) {
        record[21] = 1u;
        return;
    }
    uint gridX = x * limits.localX, gridY = y * limits.localY, gridZ = z * limits.localZ;
    record[0] = 0u;
    record[1] = 0u;
    record[2] = 0u;
    record[3] = limits.localX;
    record[4] = 0u;
    record[5] = 0u;
    record[6] = 0u;
    record[7] = limits.localY;
    record[8] = gridX;
    record[9] = gridY;
    record[10] = gridZ;
    record[11] = limits.localZ;
    record[12] = x;
    record[13] = y;
    record[14] = z;
    record[15] = 0u;
    record[16] = x;
    record[17] = y;
    record[18] = z;
    record[19] = gridZ > 1u ? 3u : gridY > 1u ? 2u : 1u;
    record[20] = 1u;
