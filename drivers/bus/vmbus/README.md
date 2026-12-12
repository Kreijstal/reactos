# Experimental Hyper-V drivers

These standalone AMD64 drivers were adapted from
[LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc/drivers)
under GPL-3.0-or-later. See the repository's COPYING3. The VMBus source
comes from bus/vmbus, the input clients from input/hyperkbd and
input/hypermou, and the integration client from base/vmic.

In a configured AMD64 build, run
`ninja vmbus hyperkbd hypermou vmic`. These targets are excluded from
the default build and installation media. The INF files are provided for
review. Check licensing and hardware behavior before distribution.

The bus uses the legacy affinity API on NT 5.2. The integration client
handles heartbeat, time synchronization, guest shutdown and data exchange.
Volume snapshots are omitted because the target lacks the release-writes
IOCTL. This set does not include synthetic storage, networking, graphics or
dynamic memory.

For guest validation, use a disposable Hyper-V VM with legacy boot devices.
Check enumeration of the VMBus ACPI device, channel negotiation, synthetic
input, heartbeat and shutdown. A successful cross-build does not establish
that this driver can boot or enumerate devices in a guest.
