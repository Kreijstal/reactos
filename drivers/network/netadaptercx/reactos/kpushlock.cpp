/*
 * PROJECT:     ReactOS NetAdapterCx
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Push lock wrapper of the runtime library
 * COPYRIGHT:   Copyright 2026 Justin Miller <justin.miller@reactos.org>
 */

/* Callers enter a critical region around the lock, see KLockHolder.h */

#include <ntosp.h>
#include <KPushLock.h>
extern "C" {
VOID FASTCALL ExfAcquirePushLockShared(PEX_PUSH_LOCK);
VOID FASTCALL ExfReleasePushLockShared(PEX_PUSH_LOCK);
VOID FASTCALL ExfAcquirePushLockExclusive(PEX_PUSH_LOCK);
VOID FASTCALL ExfReleasePushLockExclusive(PEX_PUSH_LOCK);
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::InitializeInner(VOID)
{
    m_Lock = 0;
#if DBG
    m_ExclusiveOwner = nullptr;
#endif
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::AcquireShared(VOID)
{
    ExfAcquirePushLockShared(&m_Lock);
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::ReleaseShared(VOID)
{
    ExfReleasePushLockShared(&m_Lock);
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::AcquireExclusive(VOID)
{
    ExfAcquirePushLockExclusive(&m_Lock);
#if DBG
    m_ExclusiveOwner = KeGetCurrentThread();
#endif
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::ReleaseExclusive(VOID)
{
#if DBG
    NT_ASSERT(m_ExclusiveOwner == KeGetCurrentThread());
    m_ExclusiveOwner = nullptr;
#endif
    ExfReleasePushLockExclusive(&m_Lock);
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::AssertLockHeld(VOID)
{
#if DBG
    NT_ASSERT(m_ExclusiveOwner == KeGetCurrentThread());
#endif
}

_Use_decl_annotations_
PAGED
VOID
KPushLockBase::AssertLockNotHeld(VOID)
{
#if DBG
    NT_ASSERT(m_ExclusiveOwner != KeGetCurrentThread());
#endif
}

_Use_decl_annotations_
PAGED
KPushLock::KPushLock() noexcept
{
    InitializeInner();
}

_Use_decl_annotations_
PAGED
KPushLock::~KPushLock()
{
}

_Use_decl_annotations_
PAGED
VOID
KPushLockManualConstruct::Initialize(VOID)
{
    InitializeInner();
}
