/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * PURPOSE:          Native driver for dxg implementation
 * FILE:             win32ss/reactx/dxg/dd.c
 * PROGRAMER:        Sebastian Gasiorek (sebastian.gasiorek@reactos.org)
 */

#include <dxg_int.h>

/*++
* @name intDdCanCreateSurfaceOrBuffer
* @implemented
*
* Asks the driver if it can create a surface or a buffer. The driver gets copies of
* the structures, they contain addresses of the kernel that the program must neither
* see nor change.
*
* @param HANDLE DdHandle
* Handle to DirectDraw object
*
* @param PDD_CANCREATESURFACEDATA puSurfaceData
* Pointer to the in/out structure of the program
*
* @param BOOL D3DBuffer
* TRUE for a Direct3D buffer, FALSE for a surface
*
* @remarks.
* Only used internally in dxg.sys
*--*/
DWORD
FASTCALL
intDdCanCreateSurfaceOrBuffer(
    HANDLE DdHandle,
    PDD_CANCREATESURFACEDATA puSurfaceData,
    BOOL D3DBuffer)
{
    PEDD_DIRECTDRAW_LOCAL peDdL;
    PEDD_DIRECTDRAW_GLOBAL peDdGl;
    DD_CANCREATESURFACEDATA SurfaceData;
    DDSURFACEDESC2 SurfaceDesc;
    DDSURFACEDESC *puSurfaceDesc = NULL;
    PDD_CANCREATESURFACE pfnCanCreate = NULL;
    DWORD RetVal = DDHAL_DRIVER_NOTHANDLED;
    BOOL Captured = TRUE;

    _SEH2_TRY
    {
        ProbeForWrite(puSurfaceData, sizeof(*puSurfaceData), 1);
        SurfaceData = *puSurfaceData;
        puSurfaceDesc = SurfaceData.lpDDSurfaceDesc;
        ProbeForWrite(puSurfaceDesc, sizeof(DDSURFACEDESC), 1);
        RtlZeroMemory(&SurfaceDesc, sizeof(SurfaceDesc));
        RtlCopyMemory(&SurfaceDesc, puSurfaceDesc, sizeof(DDSURFACEDESC));
        if (SurfaceDesc.dwSize == sizeof(DDSURFACEDESC2))
        {
            ProbeForWrite(puSurfaceDesc, sizeof(DDSURFACEDESC2), 1);
            RtlCopyMemory(&SurfaceDesc, puSurfaceDesc, sizeof(DDSURFACEDESC2));
            SurfaceDesc.dwSize = sizeof(DDSURFACEDESC2);
        }
        else if (SurfaceDesc.dwSize != sizeof(DDSURFACEDESC))
        {
            Captured = FALSE;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Captured = FALSE;
    }
    _SEH2_END;
    if (!Captured)
        return RetVal;

    peDdL = (PEDD_DIRECTDRAW_LOCAL)DdHmgLock(DdHandle, ObjType_DDLOCAL_TYPE, FALSE);
    if (!peDdL)
        return RetVal;

    peDdGl = peDdL->peDirectDrawGlobal2;
    gpEngFuncs.DxEngLockHdev(peDdGl->hDev);

    if (D3DBuffer)
        pfnCanCreate = peDdGl->d3dBufCallbacks.CanCreateD3DBuffer;
    else if (peDdGl->ddCallbacks.dwFlags & DDHAL_CB32_CANCREATESURFACE)
        pfnCanCreate = peDdGl->ddCallbacks.CanCreateSurface;

    if (pfnCanCreate)
    {
        // assign out DirectDrawGlobal to SurfaceData
        SurfaceData.lpDD = (PDD_DIRECTDRAW_GLOBAL)peDdGl;
        SurfaceData.lpDDSurfaceDesc = (DDSURFACEDESC *)&SurfaceDesc;
        RetVal = pfnCanCreate(&SurfaceData);
    }

    gpEngFuncs.DxEngUnlockHdev(peDdGl->hDev);
    InterlockedDecrement((VOID*)&peDdL->pobj.cExclusiveLock);

    if (pfnCanCreate)
    {
        _SEH2_TRY
        {
            /* The driver may have changed the pixel format */
            RtlCopyMemory(puSurfaceDesc,
                          &SurfaceDesc,
                          SurfaceDesc.dwSize == sizeof(DDSURFACEDESC2) ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC));
            puSurfaceData->ddRVal = SurfaceData.ddRVal;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            RetVal = DDHAL_DRIVER_NOTHANDLED;
        }
        _SEH2_END;
    }

    return RetVal;
}

DWORD
NTAPI
DxDdCanCreateSurface(
    HANDLE DdHandle,
    PDD_CANCREATESURFACEDATA SurfaceData)
{
    return intDdCanCreateSurfaceOrBuffer(DdHandle, SurfaceData, FALSE);
}
