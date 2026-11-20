// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include "LzmaDec.h"
#include "XnuBootFormat.h"
#include "ram_sha256.h"

#undef memcpy

#define MI6_PAYLOAD_HEADER_BYTES 64
#define LZMA_HEADER_BYTES 13

// The pointer gives the PE a relocation entry for loaders that require one.
extern CONST UINT8 *CONST Mi6Payload;
extern CONST UINT8 Mi6PayloadEnd[];
extern CONST UINT8 Mi6PayloadSha256[32];

typedef struct {
  ISzAlloc Allocator;
  EFI_BOOT_SERVICES *Services;
} RAM_DECODER;

VOID *EFIAPI CopyMem(VOID *Destination, CONST VOID *Source, UINTN Length) {
  UINT8 *Output = Destination;
  CONST UINT8 *Input = Source;
  if ((UINTN)Output > (UINTN)Input && (UINTN)Output - (UINTN)Input < Length) {
    while (Length != 0) {
      --Length;
      Output[Length] = Input[Length];
    }
  } else {
    for (UINTN Index = 0; Index < Length; ++Index) {
      Output[Index] = Input[Index];
    }
  }
  return Destination;
}

VOID *memcpy(VOID *Destination, CONST VOID *Source, UINTN Length) {
  return CopyMem(Destination, Source, Length);
}

STATIC VOID *DecoderAllocate(ISzAllocPtr Allocator, size_t Size) {
  CONST RAM_DECODER *Decoder = (CONST RAM_DECODER *)Allocator;
  VOID *Memory = NULL;
  if (Size == 0 || Size > 32 * 1024 * 1024 ||
      EFI_ERROR(Decoder->Services->AllocatePool(EfiLoaderData, Size, &Memory))) {
    return NULL;
  }
  return Memory;
}

STATIC VOID DecoderFree(ISzAllocPtr Allocator, VOID *Memory) {
  CONST RAM_DECODER *Decoder = (CONST RAM_DECODER *)Allocator;
  if (Memory != NULL) {
    Decoder->Services->FreePool(Memory);
  }
}

STATIC BOOLEAN CrcMatches(EFI_BOOT_SERVICES *Services, CONST UINT8 *Data, UINTN Size,
                          UINT32 Expected) {
  UINT32 Actual;
  return !EFI_ERROR(Services->CalculateCrc32((VOID *)Data, Size, &Actual)) && Actual == Expected;
}

STATIC BOOLEAN CheckImage(CONST UINT8 *Image, UINTN Size) {
  if (Size < 96 || Image[0] != 'M' || Image[1] != 'Z') {
    return FALSE;
  }
  UINT32 Pe = Mi6U32(Image + 60);
  if (Pe > Size - 96) {
    return FALSE;
  }
  CONST UINT8 *Header = Image + Pe;
  return Mi6U32(Header) == 0x4550 && Header[4] == 0x64 && Header[5] == 0xaa &&
         Header[24] == 0x0b && Header[25] == 0x02 && Header[92] == 10 && Header[93] == 0;
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE Parent, EFI_SYSTEM_TABLE *Table) {
  EFI_BOOT_SERVICES *Services = Table->BootServices;
  MI6_BOOT_PAYLOAD Header;
  CONST UINT8 *Payload = Mi6Payload;
  if ((UINTN)Mi6PayloadEnd <= (UINTN)Payload ||
      !Mi6PayloadHeader(Payload, (UINTN)Mi6PayloadEnd - (UINTN)Payload, &Header) ||
      Header.Flags != 3 || Header.Delay != 0) {
    return EFI_COMPROMISED_DATA;
  }
  CONST UINT8 *Encoded = Payload + MI6_PAYLOAD_HEADER_BYTES;
  if (Encoded[0] != 0x5d || Mi6U32(Encoded + 1) != 8 * 1024 * 1024 ||
      Mi6U64(Encoded + 5) != Header.Expanded ||
      !CrcMatches(Services, Encoded, (UINTN)Header.Stored, Header.StoredCrc)) {
    return EFI_COMPROMISED_DATA;
  }

  UINT8 *Image = NULL;
  EFI_STATUS Status = Services->AllocatePool(EfiLoaderData, (UINTN)Header.Expanded,
                                             (VOID **)&Image);
  if (EFI_ERROR(Status)) {
    return Status;
  }
  SizeT InputSize = (SizeT)Header.Stored - LZMA_HEADER_BYTES;
  SizeT ImageSize = (SizeT)Header.Expanded;
  ELzmaStatus DecodeStatus;
  RAM_DECODER Decoder = {{DecoderAllocate, DecoderFree}, Services};
  SRes Result = LzmaDecode(Image, &ImageSize, Encoded + LZMA_HEADER_BYTES, &InputSize,
                           Encoded, 5, LZMA_FINISH_END, &DecodeStatus, &Decoder.Allocator);
  EFI_HANDLE Child = NULL;
  Status = EFI_COMPROMISED_DATA;
  if (Result == SZ_OK && DecodeStatus == LZMA_STATUS_FINISHED_WITH_MARK &&
      InputSize == Header.Stored - LZMA_HEADER_BYTES && ImageSize == Header.Expanded &&
      CrcMatches(Services, Image, ImageSize, Header.ExpandedCrc) &&
      CheckImage(Image, ImageSize)) {
    UINT8 Digest[32];
    Mi6Sha256(Image, ImageSize, Digest);
    UINT8 Difference = 0;
    for (UINTN Index = 0; Index < sizeof(Digest); ++Index) {
      Difference |= Digest[Index] ^ Mi6PayloadSha256[Index];
    }
    if (Difference == 0) {
      Status = Services->LoadImage(FALSE, Parent, NULL, Image, ImageSize, &Child);
      // EFI_SECURITY_VIOLATION can leave a handle for a prohibited image.
      if (EFI_ERROR(Status) && Child != NULL) {
        Services->UnloadImage(Child);
      }
    }
  }
  Services->FreePool(Image);
  if (EFI_ERROR(Status)) {
    return Status;
  }
  return Services->StartImage(Child, NULL, NULL);
}
