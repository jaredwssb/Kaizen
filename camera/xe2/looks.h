/* Made by looks.py. Matrix, tone curve and chroma as the EXR II's registers hold them. */
enum { LOOK_MATRIX = 6, LOOK_CURVE = 14, LOOK_CHROMA = 2, LOOK_WORDS = 22 };
struct look {
    uint16_t warm[2];           /* red and blue light, 256 as metered */
    uint8_t stops;              /* of dynamic range beyond 100 % */
    uint8_t iso[2];             /* the lowest and highest of Auto: 0 for 200 to 5 for 6400 */
    uint8_t halation;           /* processed photos only, 0 to 100 */
    int16_t light[9], back[9];  /* metered light to the curve and back, 1024 is 1; no way back is 0 */
    uint32_t words[LOOK_WORDS];
};
static const struct look looks[7] = {
    {   /* Daylight */
        { 256, 256 }, 0, { 0, 4 }, 0, { 1321, -307, 10, -31, 1157, -102, 92, -297, 1229 },
        { 798, 215, 11, 16, 930, 77, -56, 209, 871 }, {
        0x1ecd0529, 0x0000000a, 0x04851fe1, 0x00001f9a, 0x1ed7005c, 0x000004cd, 0x02880000, 0x084b0677,
        0x0b8d0a1f, 0x0f700cd9, 0x13421172, 0x19aa16e3, 0x21251c29, 0x278d2495, 0x2ce82a84, 0x31172eff,
        0x347032dd, 0x39ef3796, 0x3db83bd4, 0x3fff3fa9, 0x00000500, 0x00000566, } },
    {   /* Chrome */
        { 256, 256 }, 1, { 1, 4 }, 0, { 1321, -307, 10, 10, 1113, -99, 72, -64, 1016 },
        { 791, 219, 13, -12, 944, 92, -57, 44, 1037 }, {
        0x1ecd0529, 0x0000000a, 0x0459000a, 0x00001f9d, 0x1fc00048, 0x000003f8, 0x020700c5, 0x07b505fc,
        0x0ad4096d, 0x0eae0c1d, 0x12a410c0, 0x196e166c, 0x219d1c29, 0x287b2556, 0x2e1c2ba0, 0x32633040,
        0x35b7342b, 0x3b0138d0, 0x3e5b3cae, 0x3fff3fe5, 0x000003ae, 0x00000385, } },
    {   /* Golden Hour */
        { 287, 215 }, 1, { 1, 4 }, 42, { 1479, -307, 9, -34, 1157, -86, 103, -297, 1032 },
        { 713, 192, 10, 16, 930, 77, -67, 248, 1037 }, {
        0x1ecd0529, 0x0000000a, 0x04851fe1, 0x00001f9a, 0x1ed7005c, 0x000004cd, 0x041900f6, 0x096c07a4,
        0x0c940b35, 0x104a0dd0, 0x13e1122e, 0x19db1748, 0x20c41c29, 0x26de2409, 0x2c0529b3, 0x30202e13,
        0x337d31e6, 0x392336ab, 0x3d3e3b30, 0x3fff3f65, 0x00000566, 0x00000500, } },
    {   /* Alpine */
        { 251, 266 }, 0, { 0, 3 }, 0, { 1295, -307, 11, -30, 1157, -106, 90, -297, 1278 },
        { 814, 219, 11, 16, 930, 77, -54, 201, 838 }, {
        0x1ecd0529, 0x0000000a, 0x04851fe1, 0x00001f9a, 0x1ed7005c, 0x000004cd, 0x01350000, 0x07070544,
        0x0a3a08c9, 0x0e320b8d, 0x124b1056, 0x19541635, 0x21d21c29, 0x28c92596, 0x2e7d2bfb, 0x32c730a2,
        0x3615348d, 0x3b473926, 0x3e7d3ce2, 0x3fff3fea, 0x000006cd, 0x00000766, } },
    {   /* Pastel */
        { 261, 251 }, 2, { 2, 4 }, 0, { 1347, -307, 10, -31, 1157, -100, 94, -297, 1204 },
        { 782, 211, 11, 16, 930, 77, -57, 213, 889 }, {
        0x1ecd0529, 0x0000000a, 0x04851fe1, 0x00001f9a, 0x1ed7005c, 0x000004cd, 0x0a4a0333, 0x0cb10b08,
        0x0f8c0e59, 0x12c1109e, 0x15ad144d, 0x1a67186d, 0x1fab1c29, 0x2487223a, 0x28cb26d4, 0x2c5f2a95,
        0x2f792dfa, 0x35003276, 0x39ad3756, 0x3e143a93, 0x000003cd, 0x00000400, } },
    {   /* Silver */
        { 256, 256 }, 0, { 0, 5 }, 0, { 444, 485, 96, 444, 485, 96, 444, 485, 96 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 0 }, {
        0x01e501bc, 0x00000060, 0x01e501bc, 0x00000060, 0x01e501bc, 0x00000060, 0x01000000, 0x06be0501,
        0x09ec087b, 0x0de60b3f, 0x120f1012, 0x193e1609, 0x21fd1c29, 0x291525d5, 0x2edd2c55, 0x332c3104,
        0x367534f0, 0x3b90397e, 0x3ea33d1a, 0x3fff3ff0, 0x00000400, 0x00000400, } },
    {   /* Amber */
        { 256, 256 }, 0, { 0, 5 }, 0, { 586, 640, 126, 444, 485, 96, 266, 291, 57 },
        { 0, 0, 0, 0, 0, 0, 0, 0, 0 }, {
        0x0280024a, 0x0000007e, 0x01e501bc, 0x00000060, 0x0123010a, 0x00000039, 0x04ae01eb, 0x09eb0834,
        0x0cf50ba2, 0x108e0e28, 0x140e1265, 0x19e51760, 0x20af1c29, 0x26a523e1, 0x2baa2968, 0x2fa52da7,
        0x32e3315b, 0x384e35f3, 0x3c313a40, 0x3eb73e3b, 0x00000400, 0x00000400, } },
};
/* Gain by level for each number of stops: Bezier points, two in a word, 512 is 1. */
enum { LOOK_RANGES = 3, LOOK_LIFT = 11 };
static const uint32_t look_lifts[LOOK_RANGES][LOOK_LIFT] = {
    { 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200, 0x2000200 },
    { 0x4000400, 0x4000400, 0x4000400, 0x4000400, 0x4000400, 0x4000400, 0x4000400, 0x3ae03d3, 0x3200365, 0x27b02e9, 0x2000236 },
    { 0x8000800, 0x8000800, 0x8000800, 0x8000800, 0x8000800, 0x7850800, 0x66f0728, 0x55505d0, 0x3da0461, 0x29e0371, 0x2000248 },
};
