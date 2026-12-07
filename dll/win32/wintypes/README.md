WinRT in-memory streams
======================

The DataWriter and Buffer implementations are adapted from Wine's wintypes
module at commit 51103f6de49 (storage.c and buffer.c). Original LGPL copyright
notices are retained. The accompanying WinRT IDL declarations are from the same
Wine tree. ReactOS supplies class activation, build integration and registry
entries for Windows.Storage.Streams.DataWriter and Windows.Storage.Streams.Buffer.

This is partial WinRT support: unsupported writer methods still return explicit
errors. This module does not advertise UniversalApiContract support or register
unimplemented classes. The ReactOS changes also preserve accumulated bytes when
the writer grows and expose the unstored buffer length. The DataWriter API test
covers activation, growth, detached-buffer contents and subsequent independent
writes.
