[TJpgDec R0.03 by ChaN](https://elm-chan.org/fsw/tjpgd/arc/tjpgd3.zip), src/ only.
Archive SHA-256 052fe3efbc9a8be29f31597ad009c5b51a4f6905878eb28569e0ab3d46d0c013.
The redistribution terms are at the top of tjpgd.c.

Local changes enable the 32-bit decoder, replace the string library with a
private byte fill, make assignment tests explicit, check marker lengths and
coefficient sizes, and normalize whitespace. Only used in the card experiment.
