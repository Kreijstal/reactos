#pragma once

#include <KArray.h>

namespace Rtl
{
    class KRTL_CLASS KBitmap
    {
    public:

        KBitmap() = default;
        ~KBitmap() = default;

        bool Initialize(size_t numberOfBits)
        {
            if (!numberOfBits || numberOfBits > MAXULONG)
                return false;
            size_t bitsPerMachineWord = 32;

            if (!m_storage.resize((numberOfBits + bitsPerMachineWord - 1) / bitsPerMachineWord))
                return false;

            RtlInitializeBitMap(&m_bitmap, &m_storage[0], numberOfBits);
            RtlClearAllBits(&m_bitmap);
            return true;
        }

        NONPAGED
        bool TestBit(size_t bitNumber)
        {
            return RtlCheckBit(&m_bitmap, bitNumber);
        }

        NONPAGED
        void SetBit(size_t bitNumber)
        {
            RtlSetBit(&m_bitmap, bitNumber);
        }

        NONPAGED
        void ClearBit(size_t bitNumber)
        {
            RtlClearBit(&m_bitmap, bitNumber);
        }

        size_t FindSetBits(size_t numberToFind, size_t hintIndex)
        {
            ULONG index = RtlFindSetBits(&m_bitmap, numberToFind, hintIndex);
            return index == MAXULONG ? MAXULONG_PTR : index;
        }

        size_t FindSetBitsAndClear(size_t numberToFind, size_t hintIndex)
        {
            ULONG index = RtlFindSetBitsAndClear(&m_bitmap, numberToFind, hintIndex);
            return index == MAXULONG ? MAXULONG_PTR : index;
        }

    private:
        RTL_BITMAP m_bitmap;
        Rtl::KArray<ULONG, NonPagedPoolNx> m_storage;
    };

}
