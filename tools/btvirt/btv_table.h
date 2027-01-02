/* SPDX-License-Identifier: MIT */
/* The commands and events of the Bluetooth Core specification (Vol 4 Part E), as far as btv.c treats them as more than bytes.
 * check_table.py compares the lengths with an independent description. */
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
enum { SET, ACT, CONST, READ, HANDLE, ADDR, STATUS };
#define VAR 0x100
#define LAST 1          /* switches something on: replayed after everything else; 0 as its first byte is the state after a reset */
#define EACH 2          /* several side by side, told apart by the first `key` bytes */
static const struct cmd {
	uint16_t op;
	uint8_t kind;
	uint16_t plen, rlen;    /* parameters; answer with its status. VAR: at least that long */
	uint8_t echo;           /* bytes of the parameters that come back after the status */
	uint8_t flags, key;
	uint16_t bit;           /* octet * 10 + bit in the supported commands; 0: every controller has it */
	uint16_t from;          /* READ: the command that wrote it, and what it is after a reset */
	const char *def;
} cmds[] = {
	{ 0x0401, STATUS, 5, 0 }, { 0x0402, ACT, 0, 1, .bit = 1 }, { 0x0403, SET, 9, 1, .bit = 2 }, { 0x0404, ACT, 0, 1, .bit = 3 },
	{ 0x0405, STATUS, 13, 0, .bit = 4 }, { 0x0406, STATUS, 3, 0, .bit = 5 }, { 0x0408, ADDR, 6, 7, 6, .bit = 7 }, { 0x0409, STATUS, 7, 0, .bit = 10 },
	{ 0x040a, STATUS, 7, 0, .bit = 11 }, { 0x040b, ADDR, 22, 7, 6, .bit = 12 }, { 0x040c, ADDR, 6, 7, 6, .bit = 13 },
	{ 0x040d, ADDR, 23, 7, 6, .bit = 14 }, { 0x040e, ADDR, 6, 7, 6, .bit = 15 }, { 0x040f, STATUS, 4, 0, .bit = 16 },
	{ 0x0411, STATUS, 2, 0, .bit = 17 }, { 0x0413, STATUS, 3, 0, .bit = 20 }, { 0x0415, STATUS, 2, 0, .bit = 21 }, { 0x0417, STATUS, 1, 0, .bit = 22 },
	{ 0x0419, STATUS, 10, 0, .bit = 23 }, { 0x041a, ADDR, 6, 7, 6, .bit = 24 }, { 0x041b, STATUS, 2, 0, .bit = 25 }, { 0x041c, STATUS, 3, 0, .bit = 26 },
	{ 0x041d, STATUS, 2, 0, .bit = 27 }, { 0x041f, STATUS, 2, 0, .bit = 30 }, { 0x0420, HANDLE, 2, 8, 2, .bit = 31 },
	{ 0x0428, STATUS, 17, 0, .bit = 163 }, { 0x0429, STATUS, 21, 0, .bit = 164 }, { 0x042a, STATUS, 7, 0, .bit = 165 },
	{ 0x042b, ADDR, 9, 7, 6, .bit = 187 }, { 0x042c, ADDR, 6, 7, 6, .bit = 190 }, { 0x042d, ADDR, 6, 7, 6, .bit = 191 },
	{ 0x042e, ADDR, 10, 7, 6, .bit = 192 }, { 0x042f, ADDR, 6, 7, 6, .bit = 193 }, { 0x0430, ADDR, 38, 7, 6, .bit = 194 },
	{ 0x0433, ADDR, 6, 7, 6, .bit = 197 }, { 0x0434, ADDR, 7, 7, 6, .bit = 203 }, { 0x043d, STATUS, 59, 0, .bit = 293 },
	{ 0x043e, STATUS, 63, 0, .bit = 294 }, { 0x0445, ADDR, 70, 7, 6, .bit = 321 }, { 0x0801, STATUS, 6, 0, .bit = 41 },
	{ 0x0803, STATUS, 10, 0, .bit = 42 }, { 0x0804, STATUS, 2, 0, .bit = 43 }, { 0x0807, STATUS, 20, 0, .bit = 46 },
	{ 0x0809, HANDLE, 2, 4, 2, .bit = 47 }, { 0x080b, STATUS, 7, 0, .bit = 50 }, { 0x080c, HANDLE, 2, 5, 2, .bit = 51 },
	{ 0x080d, HANDLE, 4, 3, 2, .bit = 52 }, { 0x080e, READ, 0, 3, .from = 0x080f, .def = "\0\0", .bit = 53 }, { 0x080f, SET, 2, 1, .bit = 54 },
	{ 0x0810, STATUS, 21, 0, .bit = 55 }, { 0x0811, HANDLE, 8, 3, 2, .bit = 174 }, { 0x0c01, SET, 8, 1, .bit = 56 }, { 0x0c03, ACT, 0, 1, .bit = 57 },
	{ 0x0c05, SET, 1 | VAR, 1, .flags = EACH, .key = 255, .bit = 60 }, { 0x0c08, HANDLE, 2, 3, 2, .bit = 61 },
	{ 0x0c09, READ, 0, 2, .from = 0x0c0a, .def = "\0", .bit = 62 }, { 0x0c0a, SET, 1, 1, .bit = 63 }, { 0x0c0d, ACT, 7, 5, .bit = 65 },
	{ 0x0c11, SET, 1 | VAR, 2, .flags = EACH, .key = 7, .bit = 66 }, { 0x0c12, ACT, 7, 3, .bit = 67 }, { 0x0c13, SET, 248, 1, .bit = 70 },
	{ 0x0c14, READ, 0, 249, .from = 0x0c13, .bit = 71 }, { 0x0c15, READ, 0, 3, .from = 0x0c16, .def = "\xa0\x1f", .bit = 72 },
	{ 0x0c16, SET, 2, 1, .bit = 73 }, { 0x0c17, READ, 0, 3, .from = 0x0c18, .def = "\0\x20", .bit = 74 }, { 0x0c18, SET, 2, 1, .bit = 75 },
	{ 0x0c19, READ, 0, 2, .from = 0x0c1a, .def = "\0", .bit = 76 }, { 0x0c1a, SET, 1, 1, .flags = LAST, .bit = 77 },
	{ 0x0c1b, READ, 0, 5, .from = 0x0c1c, .def = "\0\x08\x12\0", .bit = 80 }, { 0x0c1c, SET, 4, 1, .bit = 81 },
	{ 0x0c1d, READ, 0, 5, .from = 0x0c1e, .def = "\0\x10\x12\0", .bit = 82 }, { 0x0c1e, SET, 4, 1, .bit = 83 },
	{ 0x0c1f, READ, 0, 2, .from = 0x0c20, .def = "\0", .bit = 84 }, { 0x0c20, SET, 1, 1, .bit = 85 },
	{ 0x0c23, READ, 0, 4, .from = 0x0c24, .def = "\0\0\0", .bit = 90 }, { 0x0c24, SET, 3, 1, .bit = 91 },
	{ 0x0c25, READ, 0, 3, .from = 0x0c26, .def = "\x60\0", .bit = 92 }, { 0x0c26, SET, 2, 1, .bit = 93 }, { 0x0c27, HANDLE, 2, 5, 2, .bit = 94 },
	{ 0x0c28, HANDLE, 4, 3, 2, .bit = 95 }, { 0x0c29, READ, 0, 2, .from = 0x0c2a, .def = "\x01", .bit = 96 }, { 0x0c2a, SET, 1, 1, .bit = 97 },
	{ 0x0c2b, READ, 0, 2, .from = 0x0c2c, .def = "\0", .bit = 100 }, { 0x0c2c, SET, 1, 1, .bit = 101 }, { 0x0c2d, HANDLE, 3, 4, 2, .bit = 102 },
	{ 0x0c2e, READ, 0, 2, .from = 0x0c2f, .def = "\0", .bit = 103 }, { 0x0c2f, SET, 1, 1, .bit = 104 }, { 0x0c31, SET, 1, 1, .bit = 105 },
	{ 0x0c33, SET, 7, 1, .bit = 106 }, { 0x0c36, HANDLE, 2, 5, 2, .bit = 110 }, { 0x0c37, HANDLE, 4, 3, 2, .bit = 111 },
	{ 0x0c38, CONST, 0, 2, .bit = 112 }, { 0x0c39, READ, 0, 2 | VAR, .from = 0x0c3a, .def = "\x01\x33\x8b\x9e", .bit = 113 },
	{ 0x0c3a, SET, 4 | VAR, 1, .bit = 114 }, { 0x0c3f, SET, 10, 1, .bit = 121 }, { 0x0c42, READ, 0, 2, .from = 0x0c43, .def = "\0", .bit = 124 },
	{ 0x0c43, SET, 1, 1, .bit = 125 }, { 0x0c44, READ, 0, 2, .from = 0x0c45, .def = "\0", .bit = 126 }, { 0x0c45, SET, 1, 1, .bit = 127 },
	{ 0x0c46, READ, 0, 2, .from = 0x0c47, .def = "\0", .bit = 130 }, { 0x0c47, SET, 1, 1, .bit = 131 },
	{ 0x0c48, READ, 0, 2, .from = 0x0c49, .def = "\x01", .bit = 132 }, { 0x0c49, SET, 1, 1, .bit = 133 },
	{ 0x0c51, READ, 0, 242, .from = 0x0c52, .bit = 170 }, { 0x0c52, SET, 241, 1, .bit = 171 }, { 0x0c53, STATUS, 2, 0, .bit = 172 },
	{ 0x0c55, READ, 0, 2, .from = 0x0c56, .def = "\0", .bit = 175 }, { 0x0c56, SET, 1, 1, .bit = 176 }, { 0x0c57, ACT, 0, 33, .bit = 177 },
	{ 0x0c58, CONST, 0, 2, .bit = 180 }, { 0x0c59, SET, 1, 1, .bit = 181 }, { 0x0c5a, READ, 0, 2, .from = 0x0c5b, .def = "\0", .bit = 182 },
	{ 0x0c5b, SET, 1, 1, .bit = 183 }, { 0x0c5f, STATUS, 3, 0, .bit = 196 }, { 0x0c60, ADDR, 7, 7, 6, .bit = 202 }, { 0x0c63, SET, 8, 1, .bit = 222 },
	{ 0x0c66, READ, 0, 2, .from = 0x0c67, .def = "\0", .bit = 230 }, { 0x0c67, SET, 1, 1, .bit = 231 }, { 0x0c68, HANDLE, 3, 6, 2, .bit = 240 },
	{ 0x0c6c, READ, 0, 3, .from = 0x0c6d, .def = "\0\0", .bit = 245 }, { 0x0c6d, SET, 2, 1, .bit = 246 },
	{ 0x0c79, READ, 0, 2, .from = 0x0c7a, .def = "\0", .bit = 322 }, { 0x0c7a, SET, 1, 1, .bit = 323 }, { 0x0c7b, HANDLE, 2, 5, 2, .bit = 324 },
	{ 0x0c7c, HANDLE, 4, 3, 2, .bit = 325 }, { 0x0c7d, ACT, 0, 65, .bit = 326 }, { 0x0c7e, READ, 0, 3, .from = 0x0c7f, .def = "\0\0", .bit = 330 },
	{ 0x0c7f, SET, 2, 1, .bit = 331 }, { 0x0c80, READ, 0, 3, .from = 0x0c81, .def = "\0\0", .bit = 332 }, { 0x0c81, SET, 2, 1, .bit = 333 },
	{ 0x0c82, SET, 2, 1, .bit = 451 }, { 0x0c84, SET, 1, 1, .bit = 457 }, { 0x1001, CONST, 0, 9, .bit = 143 }, { 0x1002, CONST, 0, 65 },
	{ 0x1003, CONST, 0, 9, .bit = 145 }, { 0x1004, CONST, 1, 11, 1, .bit = 146 }, { 0x1005, CONST, 0, 8, .bit = 147 },
	{ 0x1009, CONST, 0, 7, .bit = 151 }, { 0x100b, CONST, 0, 3 | VAR, .bit = 295 }, { 0x100c, CONST, 0, 3, .bit = 413 },
	{ 0x100d, CONST, 0, 3 | VAR, .bit = 452 }, { 0x1401, HANDLE, 2, 5, 2, .bit = 152 }, { 0x1402, HANDLE, 2, 3, 2, .bit = 153 },
	{ 0x1403, HANDLE, 2, 4, 2, .bit = 154 }, { 0x1405, HANDLE, 2, 4, 2, .bit = 155 }, { 0x1406, HANDLE, 2, 14, 2, .bit = 156 },
	{ 0x1407, HANDLE, 3, 9, 2, .bit = 157 }, { 0x1408, HANDLE, 2, 4, 2, .bit = 204 }, { 0x1804, SET, 1, 1, .bit = 195 },
	{ 0x2001, SET, 8, 1, .bit = 250 }, { 0x2002, CONST, 0, 4, .bit = 251 }, { 0x2003, CONST, 0, 9, .bit = 252 }, { 0x2005, SET, 6, 1, .bit = 254 },
	{ 0x2006, SET, 15, 1, .bit = 255 }, { 0x2007, CONST, 0, 2, .bit = 256 }, { 0x2008, SET, 32, 1, .bit = 257 }, { 0x2009, SET, 32, 1, .bit = 260 },
	{ 0x200a, SET, 1, 1, .flags = LAST, .bit = 261 }, { 0x200b, SET, 7, 1, .bit = 262 }, { 0x200c, SET, 2, 1, .flags = LAST, .bit = 263 },
	{ 0x200d, STATUS, 25, 0, .bit = 264 }, { 0x200e, ACT, 0, 1, .bit = 265 }, { 0x200f, CONST, 0, 2, .bit = 266 }, { 0x2010, ACT, 0, 1, .bit = 267 },
	{ 0x2011, SET, 7, 1, .flags = EACH, .key = 7, .bit = 270 }, { 0x2012, ACT, 7, 1, .bit = 271 }, { 0x2013, STATUS, 14, 0, .bit = 272 },
	{ 0x2014, SET, 5, 1, .bit = 273 }, { 0x2015, HANDLE, 2, 8, 2, .bit = 274 }, { 0x2016, STATUS, 2, 0, .bit = 275 },
	{ 0x2017, ACT, 32, 17, .bit = 276 }, { 0x2018, ACT, 0, 9, .bit = 277 }, { 0x2019, STATUS, 28, 0, .bit = 280 },
	{ 0x201a, HANDLE, 18, 3, 2, .bit = 281 }, { 0x201b, HANDLE, 2, 3, 2, .bit = 282 }, { 0x201c, CONST, 0, 9, .bit = 283 },
	{ 0x2020, HANDLE, 14, 3, 2, .bit = 334 }, { 0x2021, HANDLE, 3, 3, 2, .bit = 335 }, { 0x2022, HANDLE, 6, 3, 2, .bit = 336 },
	{ 0x2023, READ, 0, 5, .from = 0x2024, .def = "\x1b\0\x48\x01", .bit = 337 }, { 0x2024, SET, 4, 1, .bit = 340 }, { 0x2025, STATUS, 0, 0, .bit = 341 },
	{ 0x2026, STATUS, 64, 0, .bit = 342 }, { 0x2027, SET, 39, 1, .flags = EACH, .key = 7, .bit = 343 }, { 0x2028, ACT, 7, 1, .bit = 344 },
	{ 0x2029, ACT, 0, 1, .bit = 345 }, { 0x202a, CONST, 0, 2, .bit = 346 }, { 0x202b, ACT, 7, 7, .bit = 347 }, { 0x202c, ACT, 7, 7, .bit = 350 },
	{ 0x202d, SET, 1, 1, .flags = LAST, .bit = 351 }, { 0x202e, SET, 2, 1, .bit = 352 }, { 0x202f, CONST, 0, 9, .bit = 353 },
	{ 0x2030, HANDLE, 2, 5, 2, .bit = 354 }, { 0x2031, SET, 3, 1, .bit = 355 }, { 0x2032, STATUS, 7, 0, .bit = 356 },
	{ 0x2035, SET, 7, 1, .flags = EACH, .key = 1, .bit = 361 }, { 0x2036, SET, 25, 2, .flags = EACH, .key = 1, .bit = 362 },
	{ 0x2037, SET, 4 | VAR, 1, .flags = EACH, .key = 1, .bit = 363 }, { 0x2038, SET, 4 | VAR, 1, .flags = EACH, .key = 1, .bit = 364 },
	{ 0x2039, SET, 2 | VAR, 1, .bit = 365 }, { 0x203a, CONST, 0, 3, .bit = 366 }, { 0x203b, CONST, 0, 2, .bit = 367 }, { 0x203c, ACT, 1, 1, .bit = 370 },
	{ 0x203d, ACT, 0, 1, .bit = 371 }, { 0x203e, SET, 7, 1, .flags = EACH, .key = 1, .bit = 372 },
	{ 0x203f, SET, 3 | VAR, 1, .flags = EACH, .key = 1, .bit = 373 }, { 0x2040, SET, 2, 1, .flags = LAST | EACH, .key = 2, .bit = 374 },
	{ 0x2041, SET, 3 | VAR, 1, .bit = 375 }, { 0x2042, SET, 6, 1, .flags = LAST, .bit = 376 }, { 0x2043, STATUS, 10 | VAR, 0, .bit = 377 },
	{ 0x2044, STATUS, 14, 0, .bit = 380 }, { 0x2045, ACT, 0, 1, .bit = 381 }, { 0x2046, ACT, 2, 1, .bit = 382 },
	{ 0x2047, SET, 8, 1, .flags = EACH, .key = 8, .bit = 383 }, { 0x2048, ACT, 8, 1, .bit = 384 }, { 0x2049, ACT, 0, 1, .bit = 385 },
	{ 0x204a, CONST, 0, 2, .bit = 386 }, { 0x204b, CONST, 0, 3, .bit = 387 }, { 0x204c, READ, 0, 5, .from = 0x204d, .def = "\0\0\0\0", .bit = 390 },
	{ 0x204d, SET, 4, 1, .bit = 391 }, { 0x204e, SET, 8, 1, .flags = EACH, .key = 7, .bit = 392 }, { 0x2059, ACT, 3, 1, .bit = 405 },
	{ 0x205a, HANDLE, 6, 3, 2, .bit = 406 }, { 0x205b, HANDLE, 5, 3, 2, .bit = 407 }, { 0x205c, HANDLE, 8, 3, 2, .bit = 410 },
	{ 0x205d, SET, 6, 1, .bit = 411 }, { 0x205e, STATUS, 65, 0, .bit = 412 }, { 0x2060, CONST, 0, 7, .bit = 415 },
	{ 0x2074, SET, 2, 1, .flags = EACH, .key = 1, .bit = 441 }, { 0x2076, HANDLE, 3, 6, 2, .bit = 443 }, { 0x2077, STATUS, 3, 0, .bit = 444 },
	{ 0x2078, HANDLE, 8, 3, 2, .bit = 445 }, { 0x2079, HANDLE, 3, 3, 2, .bit = 446 }, { 0x207a, HANDLE, 4, 3, 2, .bit = 447 },
	{ 0x207c, SET, 2, 1, .flags = EACH, .key = 1, .bit = 456 }, { 0x207d, SET, 10, 1, .bit = 460 }, { 0x207e, STATUS, 12, 0, .bit = 461 },
};

/* events that may reach the service. at: where the connection handle is, 0 = none (no event has it at 0 but those marked H0) */
#define H0 0x80
static const struct evt { uint8_t code, sub, min, at; } evts[] = {
	{ 0x01, 0, 1, 0 }, { 0x02, 0, 15, 0 }, { 0x03, 0, 11, 0 }, { 0x04, 0, 10, 0 }, { 0x05, 0, 4, 1 }, { 0x06, 0, 3, 1 }, { 0x07, 0, 255, 0 },
	{ 0x08, 0, 4, 1 }, { 0x09, 0, 3, 1 }, { 0x0a, 0, 4, 1 }, { 0x0b, 0, 11, 1 }, { 0x0c, 0, 8, 1 }, { 0x0d, 0, 21, 1 }, { 0x11, 0, 2, H0 },
	{ 0x12, 0, 8, 0 }, { 0x13, 0, 1, 0 }, { 0x14, 0, 6, 1 }, { 0x15, 0, 1, 0 }, { 0x16, 0, 6, 0 }, { 0x17, 0, 6, 0 }, { 0x18, 0, 23, 0 },
	{ 0x1a, 0, 1, 0 }, { 0x1b, 0, 3, H0 }, { 0x1c, 0, 5, 1 }, { 0x1d, 0, 5, 1 }, { 0x1e, 0, 2, H0 }, { 0x20, 0, 7, 0 }, { 0x21, 0, 22, 1 },
	{ 0x22, 0, 15, 0 }, { 0x23, 0, 13, 1 }, { 0x2c, 0, 17, 0 }, { 0x2d, 0, 9, 1 }, { 0x2e, 0, 11, 1 }, { 0x2f, 0, 255, 0 }, { 0x30, 0, 3, 1 },
	{ 0x31, 0, 6, 0 }, { 0x32, 0, 9, 0 }, { 0x33, 0, 10, 0 }, { 0x34, 0, 6, 0 }, { 0x35, 0, 6, 0 }, { 0x36, 0, 7, 0 }, { 0x38, 0, 4, H0 },
	{ 0x39, 0, 2, H0 }, { 0x3b, 0, 10, 0 }, { 0x3c, 0, 7, 0 }, { 0x3d, 0, 14, 0 }, { 0x57, 0, 2, H0 }, { 0x59, 0, 5, 1 },
	{ 0x3e, 0x01, 19, 0 }, { 0x3e, 0x02, 12, 0 }, { 0x3e, 0x03, 10, 2 }, { 0x3e, 0x04, 12, 2 }, { 0x3e, 0x05, 13, 1 }, { 0x3e, 0x06, 11, 1 },
	{ 0x3e, 0x07, 11, 1 }, { 0x3e, 0x08, 66, 0 }, { 0x3e, 0x09, 34, 0 }, { 0x3e, 0x0a, 31, 0 }, { 0x3e, 0x0b, 18, 0 }, { 0x3e, 0x0c, 6, 2 },
	{ 0x3e, 0x0d, 26, 0 }, { 0x3e, 0x0e, 16, 0 }, { 0x3e, 0x0f, 8, 0 }, { 0x3e, 0x10, 3, 0 }, { 0x3e, 0x11, 1, 0 }, { 0x3e, 0x12, 6, 0 },
	{ 0x3e, 0x13, 9, 0 }, { 0x3e, 0x14, 4, 1 }, { 0x3e, 0x18, 20, 2 },
	 { 0x3e, 0x1f, 5, 2 }, { 0x3e, 0x20, 5, 1 }, { 0x3e, 0x21, 9, 2 },
	{ 0x3e, 0x23, 12, 2 },
};

/* LE features the service may hear of. Left out, as nothing here carries them: isochronous channels (no pipe for their data),
 * direction finding, periodic advertising with responses, coding selection, channel sounding and what came later */
#define LE_FEATURES 0x000000fa0f01ffffull
