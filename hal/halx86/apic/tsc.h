
#ifndef _TSC_H_
#define _TSC_H_

#define MSR_RDTSC 0x10
#define MSR_TSC_ADJUST 0x3B

#ifndef __ASM__

extern LARGE_INTEGER HalpCpuClockFrequency;
VOID NTAPI HalpInitializeTsc(void);
BOOLEAN NTAPI HalpIsTscInvariant(VOID);
VOID NTAPI HalpSynchronizeTsc(VOID);

#ifdef _M_AMD64
#define KiGetIdtEntry(Pcr, Vector) &((Pcr)->IdtBase[Vector])
#else
#define KiGetIdtEntry(Pcr, Vector) &((Pcr)->IDT[Vector])
#endif

#endif

#endif /* !_TSC_H_ */
