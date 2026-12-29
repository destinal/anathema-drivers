// clang++ -std=c++17 -fsanitize=address,undefined tests/lps0_test.cpp && ./a.out      what is taken from a firmware's list of devices (../lps0.h)
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
enum { ACPI_TYPE_INTEGER = 1, ACPI_TYPE_STRING, ACPI_TYPE_BUFFER, ACPI_TYPE_PACKAGE };
struct O {
    uint32_t Type = 0;
    struct { uint64_t Value = 0; } Integer;
    struct { const char *Pointer = nullptr; } String;
    struct { uint32_t Count = 0; const O *Elements = nullptr; } Package;
    std::vector<O> in;
    O(uint64_t v) : Type(ACPI_TYPE_INTEGER) { Integer.Value = v; }
    O(int v) : O((uint64_t)v) {}
    O(const char *s) : Type(ACPI_TYPE_STRING) { String.Pointer = s; }
    O(std::vector<O> v) : Type(ACPI_TYPE_PACKAGE), in(v) { fix(); }
    O(const O &o) { *this = o; }
    O &operator=(const O &o) { Type = o.Type; Integer = o.Integer; String = o.String; in = o.in; fix(); return *this; }
    void fix() { Package.Count = (uint32_t)in.size(); Package.Elements = in.data(); }
};
#include <string.h>
#include "../lps0.h"
typedef std::vector<O> P;
static int checks, bad;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
static std::string of(const O &o, bool amd, size_t max = 8) {
    AnNeed n[8]; std::string s; size_t c = anNeeds(o, amd, n, max);
    for (size_t i = 0; i < c; i++) s += std::string(n[i].name) + ":" + std::to_string(n[i].deepest) + " ";
    return s;
}
static O intel(const char *name, int on, int d) { return P{name, on, P{0, P{0xff, d}}}; }
static O amd(const char *name, int on, int d) { return P{on, name, 0, d}; }
int main() {
    CHECK(of(P{intel("\\_SB.A", 1, 3), intel("\\_SB.B", 0, 3), intel("\\_SB.C", 1, 0), intel("\\_SB.D", 1, 4)}, false) == "\\_SB.A:3 \\_SB.D:4 ");
    CHECK(of(P{0, 3, P{amd("\\_SB.A", 1, 3), amd("\\_SB.B", 0, 3), amd("\\_SB.C", 1, 1)}}, true) == "\\_SB.A:3 \\_SB.C:1 ");
    O good = intel("G", 1, 3), ok = amd("G", 1, 3);
    CHECK(of(P{good, good, good}, false, 2) == "G:3 G:3 "); CHECK(of(P{good}, false, 0) == "");
    CHECK(of(P{}, false) == ""); CHECK(of(O(1), false) == ""); CHECK(of(O("x"), true) == ""); CHECK(of(P{0, 1}, true) == ""); CHECK(of(P{0, 1, 2}, true) == "");
    CHECK(of(P{ok}, true) == ""); CHECK(of(P{ok, ok, ok, ok}, true) == "");
    // a wrong entry costs only itself
    std::vector<O> wrong = { 5, "x", P{}, P{"n", 1}, P{"n", 1, 3}, P{"n", 1, P{}}, P{"n", 1, P{0, 3}}, P{"n", 1, P{1, P{0, 3}}}, P{"n", 1, P{"0", P{0, 3}}}, P{"n", 1, P{0, P{3}}}, P{"n", 1, P{0, P{}}},
        P{"n", 1, P{0, P{0, "3"}}}, P{7, 1, P{0, P{0, 3}}}, P{(const char *)nullptr, 1, P{0, P{0, 3}}}, P{"n", "1", P{0, P{0, 3}}}, P{"n", 1, P{0, P{0, 5}}}, P{"n", 1, P{0, P{0, 3}}, 0}, P{"n", 1, P{0, P{0, 3}, 0}} };
    for (auto &w : wrong) CHECK(of(P{w, good}, false) == "G:3 ");
    std::vector<O> wrongAmd = { 5, P{}, P{1, "n", 0}, P{1, 7, 0, 3}, P{"1", "n", 0, 3}, P{1, "n", 0, "3"}, P{1, "n", 0, 5}, P{1, "n", 0, 3, 0} };
    for (auto &w : wrongAmd) CHECK(of(P{0, 2, P{w, ok}}, true) == "G:3 ");
    // the shifted answers of three AMD parts
    for (const char *id : { "AMD0004", "AMD0005", "AMDI0005" }) { CHECK(anFunctions(0x1f, id) == 0x3f); CHECK(anFunctions(4, id) == 9); CHECK(anFunctions(3, id) == 3); CHECK(anFunctions(0, id) == 0); }
    for (const char *id : { "AMDI0006", "PNP0D80", "", (const char *)nullptr }) { CHECK(anFunctions(0x1f, id) == 0x1f); CHECK(anFunctions(3, id) == 3); }
    // the calls: an HP of 2024 (Microsoft's identifier with 7 and 8 only), Intel alone, all of Microsoft's, AMD, nothing
    auto calls = [](bool down, bool amd, unsigned v, unsigned m) {
        AnCall c[6]; std::string s; size_t n = anFirmwareCalls(down, amd, v, m, c);
        for (size_t i = 0; i < n; i++) s += (c[i].microsoft ? "m" : "v") + std::to_string(c[i].function) + " ";
        return s;
    };
    CHECK(calls(true, false, 0x7f, 0x181) == "v3 m7 v5 "); CHECK(calls(false, false, 0x7f, 0x181) == "v6 m8 v4 ");
    CHECK(calls(true, false, 0x7f, 0) == "v3 v5 "); CHECK(calls(false, false, 0x7f, 0) == "v6 v4 ");
    CHECK(calls(true, false, 0x7f, 0x3f9) == "v3 m3 m7 m5 v5 "); CHECK(calls(false, false, 0x7f, 0x3f9) == "v6 m6 m9 m8 m4 ");
    CHECK(calls(true, true, 0x3f, 0x1f9) == "v4 m3 v2 m7 m5 "); CHECK(calls(false, true, 0x3f, 0) == "v3 v5 ");
    CHECK(calls(true, false, 0, 0) == ""); CHECK(calls(false, false, 1, 1) == "");
    printf("low-power list: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
