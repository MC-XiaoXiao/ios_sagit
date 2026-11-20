// Adapted from the public-domain FIPS 180-3 SHA-256 implementation in
// cctools-port/cctools/ld64/src/3rd/sha256.c.
#ifndef MI6_RAM_SHA256_H
#define MI6_RAM_SHA256_H

STATIC UINT32 ShaRotate(UINT32 Word, UINT32 Bits) {
  return (Word >> Bits) | (Word << (32 - Bits));
}

STATIC VOID ShaBlock(UINT32 State[8], CONST UINT8 Block[64]) {
  STATIC CONST UINT32 Constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
  };
  UINT32 Words[64];
  for (UINTN Index = 0; Index < 16; ++Index) {
    CONST UINT8 *Word = Block + Index * 4;
    Words[Index] = ((UINT32)Word[0] << 24) | ((UINT32)Word[1] << 16) | ((UINT32)Word[2] << 8) | Word[3];
  }
  for (UINTN Index = 16; Index < 64; ++Index) {
    UINT32 First = Words[Index - 15];
    UINT32 Second = Words[Index - 2];
    UINT32 Sigma0 = ShaRotate(First, 7) ^ ShaRotate(First, 18) ^ (First >> 3);
    UINT32 Sigma1 = ShaRotate(Second, 17) ^ ShaRotate(Second, 19) ^ (Second >> 10);
    Words[Index] = Words[Index - 16] + Sigma0 + Words[Index - 7] + Sigma1;
  }

  UINT32 A = State[0], B = State[1], C = State[2], D = State[3];
  UINT32 E = State[4], F = State[5], G = State[6], H = State[7];
  for (UINTN Index = 0; Index < 64; ++Index) {
    UINT32 Sum0 = ShaRotate(A, 2) ^ ShaRotate(A, 13) ^ ShaRotate(A, 22);
    UINT32 Sum1 = ShaRotate(E, 6) ^ ShaRotate(E, 11) ^ ShaRotate(E, 25);
    UINT32 Choose = (E & F) ^ (~E & G);
    UINT32 Majority = (A & B) ^ (A & C) ^ (B & C);
    UINT32 First = H + Sum1 + Choose + Constants[Index] + Words[Index];
    H = G;
    G = F;
    F = E;
    E = D + First;
    D = C;
    C = B;
    B = A;
    A = First + Sum0 + Majority;
  }
  State[0] += A;
  State[1] += B;
  State[2] += C;
  State[3] += D;
  State[4] += E;
  State[5] += F;
  State[6] += G;
  State[7] += H;
}

STATIC VOID Mi6Sha256(CONST UINT8 *Data, UINTN Size, UINT8 Digest[32]) {
  UINT32 State[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
  };
  UINT64 BitLength = (UINT64)Size * 8;
  while (Size >= 64) {
    ShaBlock(State, Data);
    Data += 64;
    Size -= 64;
  }
  UINT8 Tail[128];
  UINTN Length = Size < 56 ? 64 : 128;
  for (UINTN Index = 0; Index < Length; ++Index) {
    Tail[Index] = 0;
  }
  for (UINTN Index = 0; Index < Size; ++Index) {
    Tail[Index] = Data[Index];
  }
  Tail[Size] = 0x80;
  for (UINTN Index = 0; Index < 8; ++Index) {
    Tail[Length - Index - 1] = (UINT8)(BitLength >> (Index * 8));
  }
  ShaBlock(State, Tail);
  if (Length == 128) {
    ShaBlock(State, Tail + 64);
  }
  for (UINTN Index = 0; Index < 32; ++Index) {
    Digest[Index] = (UINT8)(State[Index / 4] >> (24 - (Index % 4) * 8));
  }
}

#endif
