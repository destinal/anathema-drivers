/* SPDX-License-Identifier: MIT */
/* host test of btsound.h: every number has to tell one fault from another */
#include <stdio.h>
#include <stdlib.h>
#include "btsound.h"
#define CHECK(x) do { if (!(x)) { printf("test_sound.c:%d: %s\n", __LINE__, #x); exit(1); } } while (0)

int main(void)
{
	struct btsound s = { 0 };
	uint64_t f = 1000;
	for (int i = 0; i < 20; i++) btsound_frame(&s, f++, 0);         /* before the first sound */
	CHECK(s.empty == 20 && !s.gaps && !s.longest && !s.run && !s.unasked);
	for (int i = 0; i < 300; i++) btsound_frame(&s, f++, 33);
	CHECK(s.frames == 320 && s.bytes == 9900 && !s.gaps && !s.run);
	for (int i = 0; i < 3; i++) btsound_frame(&s, f++, 0);
	CHECK(s.run == 3 && !s.gaps);                                   /* a gap only once sound comes again */
	btsound_frame(&s, f++, 33);
	CHECK(s.gaps == 1 && s.longest == 3 && s.at == 324 && !s.run);
	btsound_frame(&s, f++, 0); btsound_frame(&s, f++, 33);
	CHECK(s.gaps == 2 && s.longest == 3 && s.at == 324);
	f += 7; btsound_frame(&s, f++, 33); f += 2; btsound_frame(&s, f++, 33);
	CHECK(s.unasked == 9 && s.pause == 7 && s.gaps == 2);           /* macOS did not ask: not our gap */
	btsound_put(&s, 1, 500); btsound_put(&s, 0, 400); btsound_put(&s, 1, 90);
	CHECK(s.dropped == 1 && s.peak == 500);
	for (int i = 0; i < 40; i++) btsound_frame(&s, f++, 0);
	CHECK(s.run == 40 && s.longest == 3 && s.gaps == 2);            /* nothing until the end */
	puts("btsound: good");
	return 0;
}
