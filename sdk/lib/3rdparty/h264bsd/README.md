# h264bsd

The C sources and headers come from
[oneam/h264bsd at 42bcb5d](https://github.com/oneam/h264bsd/tree/42bcb5d753ad86d84903354bf3c68423c28adb7b/src).
See [LICENSE.md](LICENSE.md) for the Android and standalone code notices
and [Apache-2.0.txt](Apache-2.0.txt) for the Apache license.

ReactOS builds the scalar C decoder for the optional Wi-Fi Display receiver.
The local change in `h264bsd_seq_param_set.c` checks the negotiated 40 by 30
macroblocks before allocating the picture and reference buffers. A future
mode extension must update that check together with the output surface size.
