#!/usr/bin/env python3
"""mutants.py [ROUNDS]: plants one mistake after the other in btv.c, btv_up.c and msbc.c; the host tests have to catch every one. A mistake that does
not compile, or whose text is not there exactly once, stops the run: it would prove nothing."""
import os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
here = os.path.dirname(os.path.abspath(__file__)); src = open(here + "/btv.c").read()
M = [
	("a renewed key is not told as encryption", "		if (e[0] == 0x30)\n			still_secret(v, e);\n", ""),
	("told although nobody asked", "!k->anew || e[2]", "!k->secret || e[2]"),
	("told although it was not renewed", "!k->anew || e[2]", "!k->anew"),
	("told more than once", "		return;\n	k->anew = 0;", "		return;"),
	("told of a link that never was", "if (k && k->secret && c[5])", "if (k && c[5])"),
	("asked to end it counts as asked", "if (k && k->secret && c[5])", "if (k && k->secret)"),
	("the end of encryption is not seen", "k->secret = p[0] ? 0 : p[3];", "k->secret |= p[3];"),
	("a failed encryption counts", "k->secret = p[0] ? 0 : p[3];", "k->secret = p[3];"),
	("the chip's own event does not settle it", "p[3];\n		k->anew = 0;", "p[3];"),
	("the event with the size is not seen", "case 0x0800: case 0x5900:", "case 0x0800:"),
	("needed settings not announced", "if (need(v, needed[k]))\n", "if (0)\n"),
	("a needed setting goes to a chip without it", " || stands_in(v, le16(c)))) {", ")) {"),
	("refused for lack of it although ours", "!stands_in(v, op) && (was_refused", "(was_refused"),
	("replay sends it to a chip without it", " && !stands_in(v, t->op);", ";"),
	("LE settings announced without LE", "!(v->told_c.b[i + 9] & 0x40)))", "0))"),
	("ours although the chip has it", "&& !supported(v, find(op)->bit); }", "; }"),
	("a reset in the middle of a search", "		if (hushed(v))\n			return true;\n", ""),
	("searches forgotten in a sleep", "	if (v->fl.n)                                    /* v->air stays", "	v->air = 0; if (v->fl.n)                        /* v->air stays"),
	("a search just started forgotten in a sleep", "		v->air |= search(le16(v->fl.cmd));", "		;"),
	("searches remembered of a chip that failed", "	v->air = 0;                                     /* reset on the bus", "	                                                /* reset on the bus"),
	("only our own resets wait for the search", "	    !v->own && v->qn && le16(c) == 0x0c03 && !c[2];", "	    false;"),
	("only the service's resets wait for the search", "v->state == UP ? !v->step && (v->phase == P_RESET || v->phase == P_RESET2) :", "v->state == UP ? false :"),
	("confirmed twice", "	if (said(v, question(op), c + 3) >= 0) {", "	if (0) {"),
	("asked anew and not told", "		v->said[asked].event = 0;", "		;"),
	("another device's confirmation held back", "v->said[i].event == event && !memcmp(v->said[i].addr, addr, 6)", "v->said[i].event == event"),
	("a refused confirmation counts", "	if (n && !ret[0])\n		took(v, c, mine);", "	took(v, c, mine);"),
	("a reset does not forget what was confirmed", "	memset(v->pend, 0, sizeof v->pend);\n	memset(v->said, 0, sizeof v->said);", "	memset(v->pend, 0, sizeof v->pend);"),
	("no address of ours", "	v->own = 1;\n	return own_next(v);", "	return false;"),
	("no address for sets", "			send_address(v, 0x2035, *h);\n			return true;", "			continue;"),
	("the public address", "	v->ops->random(v->ctx, a, 6);\n	a[5] &= 0x3f;", "	{ uint32_t i = st_find(&v->told_c, 0x1009, NULL, 0, 0); memcpy(a, v->told_c.b + i + 5, 6); }"),
	("a static address", "a[5] &= 0x3f;", "a[5] |= 0xc0;"),
	("our answer shown", "	if (mine == OWN && (!n", "	if (mine == OWN) to_host(v, BTV_EVENT, v->ev.b, 6);\n	if (mine == OWN && (!n"),
	("address given while searching", "	while (v->own) {\n		uint32_t at = v->own++;", "	while (v->own) {\n		uint32_t at = v->own++;\n		if (at < 4) continue;"),
	("search not taken up again", "		if (at > 7) {", "		if (at > 4) {"),
	("ours although the service has one", " || is_on(v, 0x2005) || !supported(v, 254)", " || !supported(v, 254)"),
	("ours forgotten over a reset", "	v->addr_set = v->unkept = v->refused = 0;", "	v->unkept = v->refused = 0;"),
	("ours again and again", "			v->addr_set = 1;                /*", "			/*"),
	("no address at a comeback", "				if (turn && own_first(", "				if (0 && own_first("),
	("no address before a call with the real one", "bool call = op == 0x200d || op == 0x2043;", "bool call = 0;"),
	("an old address kept for the next call", "bool call = op == 0x200d || op == 0x2043;", "bool call = (op == 0x200d || op == 0x2043) && !v->addr_set;"),
	("no address for a connection at a comeback", "					if (own_first(v, p->op", "					if (0 && own_first(v, p->op"),
	("silence is taken for ever", "else if (v->fl.n && now >= v->fl.until) {", "else if (0) {"),
	("the address never grows old", "(v->now - v->addr_at < ADDRESS_MS || ", "(1 || "),
	("an old address costs a running advert", " || is_on(v, 0x200a) || is_on(v, 0x200c) || is_on(v, 0x2042)))", "))"),
	("a set keeps its address for ever", "(v->now - v->set_at[*h] < ADDRESS_MS || set_on(v, h))", "(1)"),
	("a set gets an address while it is on the air", "(v->now - v->set_at[*h] < ADDRESS_MS || set_on(v, h))", "(v->now - v->set_at[*h] < ADDRESS_MS)"),
	("commands announced that we do not know", "			ret[1 + i] &= can[i];", "			;"),
	("features announced that we do not carry", "			ret[1 + i] &= (uint8_t)(LE_FEATURES >> 8 * i);", "			;"),
	("buffers for isochronous data announced", "		memset(ret + 4, 0, 3); ", "		;"),
	("the host's half of such a feature taken", "	if (op == 0x2074 && c[3] < 64 && !(LE_FEATURES >> c[3] & 1)) {", "	if (0) {"),
	("without a chip more is taken than it can", "(v->known && !supported(v, t->bit)))) {", "0)) {"),
	("without a chip a search does not start", "st || !n ? 1 : n);", "st ? 1 : n);"),
	("a connection nobody asked for", "if ((!p[4] && !d) || !new_conn(", "if (!new_conn("),
	("more packets done than were sent", "!(m = min32(m, k->out))", "!m"),
	("news of connections that are gone", "	if (t->at && !(k = conn(v, le16(p + (t->at & 0x7f))))) {", "	if (t->at && !(k = conn(v, le16(p + (t->at & 0x7f)))) && 0) {"),
	("connections stay when the chip goes", "			to_host(v, BTV_EVENT, e, 6);\n		}\n	for (int i = 0; i < BTV_PENDS", "			}\n	for (int i = 0; i < BTV_PENDS"),
	("settings are not given again", "				if (turn) {\n					send_op(", "				if (0) {\n					send_op("),
	("switched on before it is set up", "(v->phase == P_LAST ? LAST : 0)", "(v->phase == P_REPLAY ? LAST : 0)"),
	("sets go while they are on", "case 0x203d: st = is_on(v, 0x2039) ? 0x0c : 0;", "case 0x203d: st = 0;"),
	("an answer of the wrong length goes through", "	if (n > 252 || (t && !(t->rlen & VAR) && n > want))", "	if (n > 252)"),
	("an answer nobody asked for goes through", "			note(v, BTV_N_UNASKED, op);", "			to_host(v, BTV_EVENT, e, n);"),
	("the service had let go", "	if (v->open)\n		v->ops->to_host", "	v->ops->to_host"),
	("nonsense without end", "	if (++v->bads >= BADS)", "	if (0)"),
	("floods without end", " > PER_SECOND) {", " > 1u << 30) {"),
	("a report that does not add up", "		if (!reports_fit(p, n, 24, 23))", "		if (0)"),
	("a refusal the service ends over", "	if (st && t && c[2] == t->plen && (insists(t->op) || (v->maker && t->op == 0x0c5b))) {", "	if (0) {"),
	("a silent command is sent for ever", "		if (op == v->silent)\n			v->mute", "		if (0)\n			v->mute"),
	("one silence is enough", "		if (op == v->silent)\n			v->mute", "		if (1)\n			v->mute"),
	("a controller without buffers", "(op == 0x1003 || op == 0x1005))\n			return false;", "(op == 0x1003))\n			return false;"),
	("no page 2 is a refusal", "	else if (v->known && least(v, c))\n		;\n", ""),
	("LE buffers made up", "			memcpy(r + 1, v->told_c.b + i + 5, 3);", "			;"),
	("a refused Reset is told", "le16(c) == 0x0c03 && (!n || ret[0]))", "0)"),
	("a refused address is never tried again", "v->now - ADDRESS_MS + 1000;     /*", "v->now; /*"),
	("a mute command is given again", "turn = turn && !is_mute(v, t->op) &&", "turn = turn &&"),
	("1003 only when it is on the list", "supported(v, t->bit) || t->op == 0x1003 || t->op == 0x1005", "supported(v, t->bit)"),
	("one silence costs every connection", "now >= v->fl.until && spared(v))", "now >= v->fl.until && 0)"),
	("spared again and again", "|| v->fl.again || v->doubt", "|| v->doubt"),
	("spared with nobody connected", "v->state != READY || !any ||", "v->state != READY ||"),
	("spares what starts something", "		case 0x0401: case 0x0405: case 0x0409:", "		case 0x0401: case 0x0409:"),
	("the lost one is not answered", "		answer1(v, v->fl.cmd, 0x0c);\n", ""),
	("does not ask whether the chip lives", "			send_op(v, 0x1009, NULL, 0);\n			v->fl.mine = PROBE;", "			v->doubt = 0;"),
	("buffers larger than we hold", " && le16(ret + 1) > BTV_DATA - 4)", " && 0)"),
	("an adapter without an address", "		if (op == 0x1009 && !(ret[1]", "		if (0 && !(ret[1]"),
	("asks beyond the chip's room", "		v->doubt = v->now + CMD_MS;\n		pump(v);", "		send_op(v, 0x1009, NULL, 0);\n		v->fl.mine = PROBE;"),
	("data is no sign of life", "		v->doubt = 0;\n		if (kind == BTV_SCO) {\n", "		if (kind == BTV_SCO) {\n"),
	("an answer is no sign of life", "		v->doubt = 0;\n		v->credit = ", "		v->credit = "),
	("silent twice in a row is spared", " || v->doubt || !t", " || !t"),
	("what waits behind a silence stays there", "CMD_MS;\n		pump(v);", "CMD_MS;"),
	("two resets at each other's heels, the service's", "if (!said && le16(c) == 0x0c03 && clean(v))", "if (0)"),
	("two resets at each other's heels, ours", "if (v->step || clean(v))", "if (v->step)"),
	("clean although it was told something", "		v->clean_at = 0;\n	v->fl.until", "		;\n	v->fl.until"),
	("clean for ever", "v->clean_at && v->now - v->clean_at < CLEAN_MS", "v->clean_at"),
	("another chip is clean too", "	v->clean_at = v->doubt = 0;\n", "	v->doubt = 0;\n"),
	("Off and On is no other try", "	memset(v->mute, 0, sizeof v->mute);             /* Off", "	/* Off"),
	("maker: fce9 answered with nine bytes", "	case 0xfce9: return 1; ", "	case 0xfce9: return 9; "),
	("maker: fcfe without its 02", "		r[3] = 0x02;\n", "		;\n"),
	("maker: the public address on the air", "		p[5] = 1;                               /* a random", "		p[5] = 0;                               /* a random"),
	("maker: sets with the public address", "		p[10] = 1; p[19]", "		p[10] = 0; p[19]"),
	("maker: new parameters without a pause", "	if (on && (!a->on || !has(v, op, p, np)))", "	if (on && !a->on)"),
	("maker: two kinds of command mixed", "	if (newer(v)) {\n		for", "	if (0) {\n		for"),
	("maker: turned on without saying how", "if (p[1] && (!a->params[5] || (", "if (p[1] && (("),
	("maker: takes the service's own advertiser", "((is_on(v, 0x200a) || is_on(v, 0x2036)) && !v->ours)))\n			return 0x0c;", "0))\n			return 0x0c;"),
	("maker: a number that is not there", "	if (p[0] >= BTV_ADVERTS)\n		return 0x07;\n", "	if (p[0] >= BTV_ADVERTS)\n		return 0;\n"),
	("maker: unknown kinds taken", "		if ((p[5] != 0 && p[5] != 2 && p[5] != 3) || p[7])", "		if (0)"),
	("maker: a refusal told as done", "		v->busy_st = st;\n		v->noes +=", "		v->noes +="),
	("maker: silence over an advert has no name", "			if (v->fl.n && v->fl.mine == ADVERT)", "			if (0)"),
	("maker: sent to a chip that is silent about it", "	if (n && is_mute(v, le16(c)) &&", "	if (0 &&"),
	("maker: promised for a chip that is silent about it", "v->known && (adverts_mute(v) || !(", "v->known && (0 || !("),
	("maker: told every ten seconds that nothing changed", "			v->advert_at = NEVER;           /*", "			v->advert_at = v->now + ADVERT_MS;           /*"),
	("maker: a chip that is back waits for its advert", "			v->ours = 0;\n			v->advert_at = 0;", "			v->ours = 0;"),
	("maker: what was before is not put back", "		*a = v->was;\n		v->busy = UNDO;", "		v->busy = UNDO;"),
	("maker: forgotten when refused twice", "	} else {                                        /* one the service was told is on", "	} else if (v->busy == UNDO && a && !(a->on = 0)) { v->busy = OVER; } else {                                        /* one the service was told is on"),
	("maker: on beside the address", "		if (le16(c) == 0x2005 && v->ours && is_on(v, 0x200a) && !v->hold)\n			v->hold = ADDRESS;\n", ""),
	("maker: a refused search is not tried again", "&& v->ours && looks(le16(c), c + 3)) {", "&& 0) {"),
	("maker: does not come back after a search", "	if (v->hold == SEARCHING && !(v->air & 3) && !le_pend(v))\n		v->hold = FREE;\n", ""),
	("maker: a made-up yes beside a search", "		if (a->on && v->hold == SEARCHING)\n			v->hold = FREE; ", "		if (0)\n			v->hold = FREE; "),
	("maker: a refused advert at the return is a fault", "				if (v->ours && (t->op == 0x2006 ||", "				if (0 && (t->op == 0x2006 ||"),
	("maker: settings refused at the return are a fault", "(t->op == 0x2006 || t->op == 0x2008 || t->op == 0x200a ||", "(t->op == 0x200a ||"),
	("maker: new settings refused at the return are a fault", "t->op == 0x2036 || t->op == 0x2037 || t->op == 0x2039)) {", "t->op == 0x2039)) {"),
	("maker: refused as fast as macOS asks", "v->now < v->no_at)", "0)"),
	("maker: the first refusals are slow too", "v->noes < NOES ? 0 : v->now + NO_MS", "v->now + NO_MS"),
	("maker: a stop makes the refusals fast again", "le16(c) == 0xfd4d && c[4])", "le16(c) == 0xfd4d)"),
	("maker: the refusals are never forgotten", "				v->noes = 0;\n", "				;\n"),
	("maker: nobody wakes the held start", "			next = v->no_at;", "			;"),
]
UP = [        # in btv_up.c, against test_up.c
	("loads again and again", "	if (past->loads && !bare)\n		return settled(b, past); ", "	if (0) return BTV_UP_FAILED; "),
	("tries for ever", "	if (++past->fails < TRIES)", "	if (1)"),
	("loads for ever", "	if (past->loads + past->fails >= TRIES) {", "	if (0) {"),
	("a later try gets fewer turns", "	past->loads = past->fails = 0;\n	return BTV_UP_FAILED;\n}\n\n/* what", "	return BTV_UP_FAILED;\n}\n\n/* what"),
	("loads without its files", "	if (!btfw_files_there(b))\n		return BTV_UP_NO_FILES;\n", ""),
	("only the first file asked for", "	if (!btfw_files_there(b))\n", "	const uint8_t *d1; size_t l1; if (!b->ops->file(b->ctx, b->files[0], &d1, &l1))\n"),
	("a reset after MediaTek's", "	if (maker == BTFW_MEDIATEK || b->stays)", "	if (b->stays)"),
	("waits for one that stays", "	if (maker == BTFW_MEDIATEK || b->stays)", "	if (maker == BTFW_MEDIATEK)"),
	("a load of nothing", "	if (!b->nfiles)", "	if (0)"),
	("Qualcomm's is reset", "maker == BTFW_QUALCOMM ? BTV_UP_LEAVES", "0 ? BTV_UP_LEAVES"),
	("not needed taken for a failure", "	if (r == BTFW_NOT_NEEDED)", "	if (0)"),
	("a failed load taken for a good one", "	if (r)\n		return again(past);", ""),
	("old bytes stay in the pipe", "btfw_settle(b) < 0 ?", "0 ?"),
	("no release", "	b->release = release;", "	(void)release;"),
	("no use taken for a failure", "case BTFW_REFUSED: return BTV_UP_NO_USE;", "case BTFW_REFUSED: return again(past);"),
]
FW = here + "/../../AnathemaBTFirmware"
GONE = [      # in btgone.h, against test_gone.c
	("gone at once", "return t >= BTGONE_MS ? 0", "return t >= 0 ? 0"),
	("a time too short for a slow return", "BTGONE_MS 10000u", "BTGONE_MS 3000u"),
	("gone although it is back", "g->away = 0;", ""),
	("never lost", "g->away = 1;", ""),
	("the time of the first pull", "g->away = 1; g->since = now;", "if (!g->away && !g->since) g->since = now; g->away = 1;"),
	("gone while asleep", "|| g->asleep", ""),
	("asleep for good", "g->asleep = !!down;", "g->asleep |= !!down;"),
	("no time of its own after waking", "g->asleep = !!down; g->since = now;", "g->asleep = !!down;"),
]
CALL = [        # calls in 16 kHz: the layer around the coder
	("numbers do not count", "kSeq[m->seq++ & 3]", "kSeq[m->seq & 3]"),
	("the pool worked out", "	e->s16BitPool = 26; ", "	"),
	("old bytes in the frame", "		memset(f, 0, MSBC_AIR); ", "		"),
	("a frame twice is played twice", "		if (gap == 3)\n			return; ", "		if (gap == 3)\n			gap = 0; "),
	("a gap is not filled", "		for (; gap; gap--)\n			fill(m, now);", "		;"),
	("a headset that counts wrongly is not heard", "gap && m->odd <= 2", "gap"),
	("an adapter that marks everything is not heard", "marked && m->marks <= 8", "marked"),
	("marked bytes are played", "marked |= m->marked[i];", ";"),
	("a hole is not faded", "return t >= FADE ? 0 : m->hole[t % m->lag] * (int32_t)(FADE - t) / FADE;", "return m->hole[t % m->lag];"),
	("the decoder's answer not looked at", " != OI_OK ||", " == 12345 ||"),
	("a head across two pieces not found", "		if (m->in_n < sizeof m->in) ", "		if (0) "),
	("nothing taken out", "	if (!much || now - t->at < THIN_MS)", "	if (1)"),
	("taken out all the time", "	if (!much || now - t->at < THIN_MS)", "	if (now - t->at < THIN_MS)"),
	("taken out with a step", "m->pcm[i] = blend(t->was[i], m->pcm[i], i, MSBC_PCM);", ";"),
	("counts with one direction silent", "	m->ahead = 0;\n	return false;", "	return true;"),
	("the decoder's first samples played", "i < SETTLE ? (int16_t)old : blend(old, m->pcm[i], (int32_t)i - SETTLE, BLEND)", "m->pcm[i]"),
	("the period of the voice not looked for", "		if (c > 0 && c * c / e > best) {", "		if (0) {"),
]
M += [
	("16 kHz without the maker look", "if (!p[0] && v->maker && p[16] == 3)", "if (!p[0] && p[16] == 3)"),
	("16 kHz for every voice link", "if (!p[0] && v->maker && p[16] == 3)", "if (!p[0] && v->maker)"),
	("raw samples to the chip", "		if (k->wide == 1)\n			msbc_down(&v->call, b + 3, n - 3, v->now);\n		else if (!k->wide)", ""),
	("coded bytes to the service", "		if (k->wide == 1)\n			msbc_up(&v->call, b + 3, n - 3, b[1] >> 4 & 3, v->now);\n		else if (!k->wide)", ""),
	("a call that ends inside a packet is held against the chip", "		if (up && kind != BTV_SCO)", "		if (up)"),
	("two calls in one coder", "	k->wide = btv_wide(v) ? 2 : 1;", "	k->wide = 1;"),
	("a second call is noise", "	k->wide = btv_wide(v) ? 2 : 1;\n	if (k->wide == 2)", "	k->wide = btv_wide(v) ? 0 : 1;\n	if (k->wide == 0)"),
	("our packets counted as the service's", "				m = k->out;             /*", "				;             /*"),
	("the maker's word for 16 kHz not known", "	case 0xfc7e: break; ", "	"),
]
M += [
	("transparent sound not asked for", "f[2] & 0x08 && ", ""),
	("EV3 not asked for", "f[3] & 0x80 && ", ""),
	("2-EV3 not asked for", " && f[5] & 0x20", ""),
	("nobody's offer is changed", "v->narrow = v->maker && !carries(v);", "v->narrow = 0;"),
	("everybody's offer is changed", "v->narrow = v->maker && !carries(v);", "v->narrow = v->maker;"),
	("an offer changed in the plain look", "v->narrow = v->maker && !carries(v);", "v->narrow = !carries(v);"),
	("the adapter before decides", "v->narrow = v->maker && !carries(v);", "v->narrow |= v->maker && !carries(v);"),
	("the command for a voice link not asked for", " || !supported(v, find(0x0428)->bit))", ")"),
	("no USB setting is a yes", "if (v->no_wide || ", "if ("),
	("only one way is listened to", "		uint32_t taken = bac_acl(&k->bac, up, b, n);", "		uint32_t taken = up ? bac_acl(&k->bac, up, b, n) : 0;"),
	("LE read as if it were the other kind", "if (v->narrow && k->type == T_ACL)", "if (v->narrow && k->type != T_SCO)"),
	("the service's end looks like the other end's", "		voice_asked(v, le16(b + 3), b[5]);", "		;"),
	("the end of what carried the call is not the service's", "(k == c || !memcmp(k->addr, c->addr, 6))", "(k == c)"),
	("an end by a lost chip is not told", "			voice_over(v, k, BTV_BY_LOST, 0x08);\n", ""),
	("an end by a close is not told", "		voice_over(v, &v->conn[i], BTV_BY_CLOSE, 0);\n", ""),
	("holes in what we hand up not seen", "	if (t - w->last > w->pause) {", "	if (0) {"),
	("coded packets not counted", "		if (k)\n			voice_way(v, &k->voice, &k->voice.up, n);", ""),
	("marked packets not counted", "k->voice.bad += (b[1] >> 4 & 3) != 0;", ""),
]
SOUND = [      # in btsound.h, against test_sound.c
	("silence before the first sound is a gap", "s->run += s->heard;", "s->run++;"),
	("a gap that is still open counts", "		s->empty++;", "		s->empty++; s->gaps++;"),
	("frames nobody asked for not seen", "s->unasked += n;", ""),
	("the longest pause is the last", "		if (n > s->pause)\n", ""),
	("lost packets not counted", "	s->dropped += !took;", ""),
	("the longest gap is the last", "		if (s->run > s->longest) {", "		{"),
]
BAC = [        # in bac.h, against test_bac.c
	("any serial line is changed", "if (c != '1' && hfp)", "if (c != '1')"),
	("only the first codec counts", "		if (c == ',')\n			s = BAC_NUMBER;", "		if (c == ',')\n			s = BAC_SKIP;"),
	("digits after the first changed too", "			s = BAC_REST;\n", "			;\n"),
	("a zero in front becomes a codec", " && c != '0') {", ") {"),
	("small letters not known", "		if (c >= 'a' && c <= 'z')\n			c -= 32;\n", ""),
	("spaces end a command", "	else if (c == ' ')\n		;  ", "	else if (c == 1)\n		;  "),
	("a line doesn't end", "	if (c == '\\r' || c == '\\n')\n		s = 0;\n	else if", "	if"),
	("codecs after nonsense", "		else if (c < '0' || c > '9')\n			s = BAC_SKIP;\n", ""),
	("any channel is RFCOMM", "		if (x != 3)\n			return;\n", ""),
	("a channel whose end isn't seen", "b->ch[i].end[up] == y)\n				b->ch[i].use = BAC_FREE;\n}", "b->ch[i].end[up] == y)\n				;\n}"),
	("any end is its end", "b->ch[i].use == BAC_OPEN && b->ch[i].end[!up] == x && b->ch[i].end[up] == y", "b->ch[i].use == BAC_OPEN"),
	("a refused channel is open", "				if (result == 0) {", "				if (1) {"),
	("'wait' is a no", "else if (result != 1)", "else"),
	("a refused one stays asked for", "				} else if (result != 1)\n					b->ch[i].use = BAC_FREE;", "				}"),
	("a number of the channel before is known already", "		b->ch[free].end[!up] = 0;\n", ""),
	("a number given to another channel", "			} else if (b->ch[i].use == BAC_OPEN && !result && b->ch[i].end[up] == x)", "			} else if (0)"),
	("a channel not asked for anew", "			if (b->ch[i].use && b->ch[i].end[up] == y)", "			if (0)"),
	("lines of the old channel go on", "						b->line[k] = 0;", "						;"),
	("the Mac's own words changed", "w->live |= up && ", "w->live |= "),
	("the other side's number taken for the Mac's", "b->ch[i].end[0] == w->cid", "b->ch[i].end[1] == w->cid"),
	("a frame for the line itself is text", " || !(h[0] >> 2))", ")"),
	("a frame that isn't data is text", "(h[1] & 0xef) != 0xef || !(h[0] & 1)", "!(h[0] & 1)"),
	("a line that began anew goes on", "		b->line[h[0] >> 2] = 0;  ", "		;  "),
	("the length isn't checked", "	if (w->len == i + 1 + n + 1)", "	if (w->len != i + 1 + 1 + n + 1)"),
	("the credit is text", "		w->data = (uint8_t)(i + 2);", "		w->data = (uint8_t)(i + 1);"),
	("a credit in any frame", "i + 1 + 1 + n + 1 && h[1] == 0xff)", "i + 1 + 1 + n + 1)"),
	("a length of two bytes not known", "if (i != (h[2] & 1 ? 2 : 3) ||", "if (i != 2 ||"),
	("the checksum is text", "i >= w->data && i + 1 < w->len", "i >= w->data"),
	("a second piece isn't looked at", "	if ((p[1] >> 4 & 3) != 1) {", "	if (1) {"),
	("a broadcast is part of it", "n < 4 || p[1] >> 6", "n < 4"),
	("only the first command of a packet", "				w->sig = 0;", "				w->live = 0;"),
	("lines share their state", "&b->line[w->head[0] >> 2]", "&b->line[1]"),
	("steps over the end of the head", "			if (w->sig < sizeof w->head)\n", ""),
]
SRC = { "bac.h": (open(here + "/bac.h").read(), "test_bac.c"), "btsound.h": (open(here + "/btsound.h").read(), "test_sound.c"), "btgone.h": (open(here + "/btgone.h").read(), "test_gone.c"), "msbc.c": (open(here + "/msbc.c").read(), "test_msbc.c"), "btv.c": (src, "test_btv.c"), "btv_up.c": (open(here + "/btv_up.c").read(), "test_up.c") }
M = [m + ("btv.c",) for m in M] + [m + ("btgone.h",) for m in GONE] + [m + ("btsound.h",) for m in SOUND] + [m + ("bac.h",) for m in BAC] + [m + ("btv_up.c",) for m in UP] + [m + ("msbc.c",) for m in CALL]
import atexit, glob, shutil
CODER = tempfile.mkdtemp(); atexit.register(shutil.rmtree, CODER)
INC = ["-isystem", here + "/sbc/encoder/include", "-isystem", here + "/sbc/decoder/include"]
for f in glob.glob(here + "/sbc/*/srce/*.c"): subprocess.run(["clang", "-w", "-O1", "-fwrapv", *INC, "-c", f, "-o", CODER + "/" + os.path.basename(f) + ".o"], check=True)
CODERS = sorted(glob.glob(CODER + "/*.o"))
ONLY = os.environ.get("ONLY")                    # one of them by its name
if ONLY: M = [m for m in M if m[0] == ONLY]
def run(m):
	name, a, b, file = m; src, test = SRC[file]
	if src.count(a) != 1: return name, "TEXT THERE %d TIMES" % src.count(a)
	with tempfile.TemporaryDirectory() as d:
		open(d + "/" + file, "w").write(src.replace(a, b))
		head = file.endswith(".h")              # the test next to the changed header, it looks there first
		if head: open(d + "/" + test, "w").write(open(here + "/" + test).read())
		c = subprocess.run(["clang", "-std=gnu2x", "-O1", "-g", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover", "-I" + here, "-I" + FW, *INC, *([d + "/" + test] if head else [d + "/" + file, here + "/" + test]), *([here + "/msbc.c"] if file == "btv.c" else []), *(CODERS if file in ("btv.c", "msbc.c") else []), "-lm", "-o", d + "/t"], capture_output=True, text=True)
		if c.returncode: return name, "DOES NOT COMPILE\n" + c.stderr
		few = sys.argv[1] if len(sys.argv) > 1 else "60"
		for rounds in (few, str(10 * int(few))) if a != b else (few,):      # some show only in rare random orders
			try: r = subprocess.run([d + "/t", rounds], capture_output=True, text=True, timeout=300)
			except subprocess.TimeoutExpired: return name, None
			if r.returncode: return name, None
		return name, "NOT CAUGHT"
if not M: sys.exit("no mistake of that name")
if any(run(("", m[1], m[1], m[3]))[1] != "NOT CAUGHT" for m in (M[0], M[-1])): sys.exit("the tests fail without any mistake planted")
with ThreadPoolExecutor(8) as x: res = list(x.map(run, M))
for name, e in res:
	if e: print("%s: %s" % (name, e))
# and the comparison of the table with the public description has to see a wrong entry
table = open(here + "/btv_table.h").read(); T = [("{ 0x0405, STATUS, 13,", "{ 0x0405, STATUS, 12,"), ("STATUS, 13, 0, .bit = 4 }", "STATUS, 13, 0, .bit = 6 }"), ("{ 0x0404, ACT, 0, 1,", "{ 0x0404, ACT, 0, 2,"), ("{ 0x0404, ACT,", "{ 0x0404, STATUS,")]
for a, b in T:
	if table.count(a) != 1: sys.exit("%s: there %d times" % (a, table.count(a)))
	with tempfile.TemporaryDirectory() as d:
		open(d + "/btv_table.h", "w").write(table.replace(a, b)); r = subprocess.run([sys.executable, here + "/check_table.py"], env=dict(os.environ, TABLE=d + "/btv_table.h"), capture_output=True, text=True)
		res.append(("table " + b, None if r.returncode == 1 and " 1 differ" in r.stdout else "NOT CAUGHT " + r.stdout + r.stderr))
M += T
bad = sum(e is not None for _, e in res)
print("%d mistakes planted, %d caught" % (len(M), len(M) - bad)); sys.exit(bad > 0)
