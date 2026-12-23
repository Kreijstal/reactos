# bnx2xemu: a BCM57810 for QEMU, over vfio-user

The driver was written without access to the hardware. `bnx2xemu.c` is a
model of a BCM57810 (14E4:168E, B0, two-port mode) at the level a driver sees
it, served to stock QEMU's `vfio-user-pci` device through libvfio-user. It uses
Linux bnx2x's headers in `../../linux` for every register address and data
structure, and reads the IRO table (the storms' RAM layout) from the same
firmware file the driver loads.

What it models:

- BAR0, the 8 MB register file, reads back what was written, except for the
  registers that act: the bootcode's mailbox and pulse in shmem (LOAD_REQ,
  LOAD_DONE, UNLOAD_REQ, UNLOAD_DONE), the hardware locks, the reset
  registers, the DMAE engine (host memory <-> GRC, completions), the IGU
  (SB acks, the SISR, attention set/clear, SB cleanup, the CAM), the GRC
  window in config space, and the "init done" and usage-counter registers a
  driver polls. The SEM fast memory and the BAR windows of the storms' RAM
  are one memory, as on the chip.
- The storms are C: the slow path queue is read when its producer moves, and
  FUNCTION_START/STOP/UPDATE, CLIENT_SETUP, HALT, TERMINATE, CFC_DEL,
  CLASSIFICATION_RULES, FILTER_RULES, RSS_UPDATE, MULTICAST_RULES,
  STAT_QUERY and SET_TIMESYNC are
  carried out and completed on the event queue or the RCQ, with status block
  indices written and the interrupt raised.
- Transmit follows the doorbell in BAR2 through start, parsing, data and
  next-page BDs and reports the packet consumer in the status block. Receive
  fills the posted BDs (USTORM producers), writes fast path CQEs and applies
  the MAC and Rx mode rules it was given.
- The Warpcore behind the EMAC MDIO interface is a CL45 register file that
  reports a 10G XFI link once the driver has unmasked the NIG link
  interrupt; the link comes as a NIG attention (attention bit 8).
- Behind the port, a host at 10.93.0.1 answers ARP, DHCP (10.93.0.50/24) and
  ping, and pings the guest once it has its address.

What this proves, and what not: the driver's side of the interfaces (the
mailbox handshake, the init tables and storm microcode going through the
DMAE, ILT, IGU, status blocks, ramrods and their completions, the BD/CQE
ring formats, doorbells, NIG/attention link handling) agrees with the model,
and the model was checked against Linux bnx2x itself (`lxrun.sh`): Linux
loads, gets a link, pings and unloads through it. It does not prove that the
real chip behaves like the model: the storm firmware does not run (the model
stands in for it), the Warpcore is not trained, and nothing about timing,
PCIe, flow control, statistics or error handling on silicon is tested.

## Running

    LIBVFIO_USER=/path/to/libvfio-user ./build.sh /some/dir
    /some/dir/bnx2xemu [-v] [-n] [-d] /tmp/bnx2x.sock bnx2x-e2-7.13.21.0.fw &
    qemu-system-x86_64 -enable-kvm -m 2048 \
      -object memory-backend-memfd,id=mem,size=2048M,share=on \
      -machine pc,memory-backend=mem \
      -device '{"driver":"vfio-user-pci","socket":{"type":"unix","path":"/tmp/bnx2x.sock"}}' ...

Guest RAM must be shared with the model (`memory-backend-memfd,share=on`).
`-v` logs every MDIO access, DMAE command and SISR read; `-n` leaves out the
MSI capability; `-d` loses every interrupt of the default status block, for
the driver's fallback (it then handles attentions and events once a second).

- `devtoggle.c` is a guest tool that disables and enables the adapter
  through SetupAPI, for the unload and reload path.
- `lxinit.c` is the /init of a Linux guest that loads Linux bnx2x against the
  model, pings, takes the link down and up, and removes the module.
  `lxrun.sh` builds that guest from an Arch Linux kernel package and runs it.
  With Linux 6.12 LTS, the stock bnx2x passes in INTx (`int_mode=1`), MSI
  (`int_mode=2`) and default modes: link up at 10000 Mb/s, 4/4 pings, link
  down/up and 2/2 pings, rmmod. Its queue statistics stay zero, as the model
  only stamps the storms' statistics counters.
