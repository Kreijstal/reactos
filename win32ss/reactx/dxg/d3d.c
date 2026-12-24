/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * PURPOSE:          Native driver for dxg implementation
 * FILE:             win32ss/reactx/dxg/d3d.c
 * PROGRAMER:        Sebastian Gasiorek (sebastian.gasiorek@reactos.org)
 */

#include <string.h>
#include <dxg_int.h>

DWORD
NTAPI
DxDdCanCreateD3DBuffer(
    HANDLE DdHandle,
    PDD_CANCREATESURFACEDATA SurfaceData)
{
    return intDdCanCreateSurfaceOrBuffer(DdHandle, SurfaceData, TRUE);
}

/* The most surfaces that one call creates */
#define MAX_SURFACES 1024

DWORD
FASTCALL
intDdCreateSurfaceOrBuffer(HANDLE hDirectDrawLocal, 
                           PEDD_SURFACE pDdSurfList, DDSURFACEDESC2 *a3, 
                           DD_SURFACE_GLOBAL *pDdSurfGlob, 
                           DD_SURFACE_LOCAL *pDdSurfLoc, 
                           DD_SURFACE_MORE *pDdSurfMore, 
                           DD_CREATESURFACEDATA *pDdCreateSurfaceData, 
                           PVOID Address)
{
  PEDD_DIRECTDRAW_LOCAL peDdL = NULL;
  PEDD_DIRECTDRAW_GLOBAL peDdGl = NULL;
  DD_SURFACE_LOCAL SurfLocal;
  DD_SURFACE_GLOBAL SurfGlobal;
  DD_SURFACE_MORE SurfMore;
  PEDD_SURFACE pCurSurf;
  DWORD RetVal = DDHAL_DRIVER_HANDLED;
  HRESULT ddRVal = DD_OK;
  DWORD dwSCnt = 0, dwCaps = 0;
  ULONG CurSurf;

  if (!pDdCreateSurfaceData)
      return FALSE;

  _SEH2_TRY
  {
      ProbeForWrite(pDdCreateSurfaceData, sizeof(*pDdCreateSurfaceData), 1);
      dwSCnt = pDdCreateSurfaceData->dwSCnt;
      if (dwSCnt == 0 || dwSCnt > MAX_SURFACES)
      {
          pDdCreateSurfaceData->ddRVal = E_FAIL;
          RetVal = FALSE;
      }
      else
      {
          ProbeForRead(pDdSurfLoc, sizeof(*pDdSurfLoc), 1);
          dwCaps = pDdSurfLoc->ddsCaps.dwCaps;
      }
  }
  _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
  {
      RetVal = FALSE;
  }
  _SEH2_END;
  if (!RetVal)
      return FALSE;

  peDdL = (PEDD_DIRECTDRAW_LOCAL)DdHmgLock(hDirectDrawLocal, ObjType_DDLOCAL_TYPE, FALSE);
  if (!peDdL)
      return FALSE;

  peDdGl = peDdL->peDirectDrawGlobal2;

  if (!(dwCaps & DDSCAPS_VISIBLE) && !(peDdGl->ddCallbacks.dwFlags & DDHAL_CB32_CREATESURFACE))
  {
      ddRVal = E_FAIL;
      RetVal = FALSE;
  }
  else
  {
      /* FIXME: The driver is not called, all surfaces are empty */
      RtlZeroMemory(&SurfGlobal, sizeof(SurfGlobal));
      RtlZeroMemory(&SurfLocal, sizeof(SurfLocal));
      RtlZeroMemory(&SurfMore, sizeof(SurfMore));

      gpEngFuncs.DxEngLockShareSem();
      gpEngFuncs.DxEngLockHdev(peDdGl->hDev);

      // create all surface objects
      for (CurSurf = 0; CurSurf < dwSCnt; CurSurf++)
      {
          pCurSurf = intDdCreateNewSurfaceObject(peDdL, NULL, &SurfGlobal, &SurfLocal, &SurfMore);
          if (!pCurSurf)
          {
              ddRVal = E_OUTOFMEMORY;
              RetVal = FALSE;
              break;
          }
          InterlockedDecrement((VOID*)&pCurSurf->pobj.cExclusiveLock);
      }

      gpEngFuncs.DxEngUnlockHdev(peDdGl->hDev);
      gpEngFuncs.DxEngUnlockShareSem();
  }

  InterlockedDecrement((VOID*)&peDdL->pobj.cExclusiveLock);

  if (ddRVal != DD_OK)
  {
      _SEH2_TRY
      {
          pDdCreateSurfaceData->ddRVal = ddRVal;
      }
      _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
      {
          RetVal = FALSE;
      }
      _SEH2_END;
  }

  return RetVal;
}

DWORD
NTAPI
DxDdCreateD3DBuffer(
    HANDLE hDirectDrawLocal,
    PEDD_SURFACE pDdSurfList,
    DDSURFACEDESC2 *a3,
    DD_SURFACE_GLOBAL *pDdSurfGlob,
    DD_SURFACE_LOCAL *pDdSurfLoc,
    DD_SURFACE_MORE *pDdSurfMore,
    DD_CREATESURFACEDATA *pDdCreateSurfaceData,
    PVOID Address)
{
    return intDdCreateSurfaceOrBuffer(hDirectDrawLocal, pDdSurfList, a3, pDdSurfGlob, pDdSurfLoc, pDdSurfMore, pDdCreateSurfaceData, Address);
}
