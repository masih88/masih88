// Cable finder (v1.13): variant parsing, database sanity and searches with values checked against the catalogs.
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>

#include "elc/cabledb.hpp"
#include "elc/registry.hpp"

using namespace elc;
using namespace elc::cabledb;
using Catch::Approx;

namespace {

const Product* byName(const char* maker, const char* name, int page = 0) {
    for (const auto& p : products()) {
        if (std::string(p.maker) == maker && std::string(p.name) == name && (page == 0 || p.page == page)) return &p;
    }
    return nullptr;
}

bool hasArt(const Hit& h, const std::string& art) {
    return std::any_of(h.matches.begin(), h.matches.end(), [&](const Variant& v) { return v.art == art; });
}

}  // namespace

TEST_CASE("Cable variants are parsed from the catalog notation") {
    const auto a = parseVariant("10093", "4G1,5");
    CHECK(a.cores == 4);
    CHECK(a.cs == Approx(1.5));
    CHECK(a.pe);
    CHECK_FALSE(a.paired);
    const auto b = parseVariant("1", "4x2x0,5");
    CHECK(b.cores == 8);
    CHECK(b.cs == Approx(0.5));
    CHECK(b.paired);
    CHECK_FALSE(b.pe);
    const auto c = parseVariant("24508", "3x1,5+3G0,25");  // motor cable with split PE
    CHECK(c.cores == 6);
    CHECK(c.cs == Approx(1.5));
    CHECK(c.pe);
    CHECK(specText(a) == "4 G 1,5 mm²");
    CHECK(specText(parseVariant("1", "2x2x0,8")) == "2 × 2 × 0,8 mm (Ø)");
    CHECK(cprRank("Aca") == 0);
    CHECK(cprRank("Eca") == 5);
    CHECK(cprRank("xyz") == -1);
}

TEST_CASE("Cable database is complete and consistent") {
    const auto& all = products();
    CHECK(all.size() >= 800);
    std::size_t nVariants = 0;
    std::set<std::string> makers;
    for (const auto& p : all) {
        makers.insert(p.maker);
        CHECK(std::string(p.name).size() >= 2);
        CHECK(p.page > 0);
        const auto v = variants(p);
        CHECK_FALSE(v.empty());
        for (const auto& x : v) {
            CHECK(x.cores >= 1);
            CHECK(x.cs > 0);
        }
        nVariants += v.size();
        if (p.tMin != kNoTemp && p.tMax != kNoTemp) CHECK(p.tMin < p.tMax);
    }
    CHECK(nVariants >= 20000);
    CHECK(makers == std::set<std::string>{"HELU", "LAPP"});
}

TEST_CASE("Known catalog entries (HELU KL&Z 27, LAPP 2026)") {
    // HELU JZ-500, catalog p. 30: 4 G 1,5 = Art.-Nr. 10093, PVC, -40 … +80 °C, not for outdoor use
    const auto* jz = byName("HELU", "JZ-500", 32);
    REQUIRE(jz);
    CHECK(jz->cat == Cat::control);
    CHECK(std::string(jz->sheath) == "PVC");
    CHECK(jz->tMin == -40);
    CHECK(jz->tMax == 80);
    CHECK((jz->flags & Pe) != 0);
    CHECK((jz->flags & Outdoor) == 0);  // "jedoch nicht im Freien"
    CHECK((jz->flags & Chain) == 0);    // only "bedingt schleppkettenfähig"
    CHECK(jz->radMrad == Approx(80));
    const auto v = variants(*jz);
    CHECK(std::any_of(v.begin(), v.end(), [](const Variant& x) { return x.art == "10093" && x.spec == "4G1,5"; }));

    // LAPP ÖLFLEX CLASSIC 110 CY: screened, 4 G 1,5 = 1135304
    const auto* cy = byName("LAPP", "ÖLFLEX® CLASSIC 110 CY");
    REQUIRE(cy);
    CHECK((cy->flags & Shield) != 0);
    const auto w = variants(*cy);
    CHECK(std::any_of(w.begin(), w.end(), [](const Variant& x) { return x.art == "1135304" && x.spec == "4G1,5"; }));

    // HELU J-Y(St)Y: installation cable, "für Erdverlegung nicht zugelassen"
    const auto* jy = byName("HELU", "J-Y(St)Y Lg", 529);
    REQUIRE(jy);
    CHECK(jy->cat == Cat::telecom);
    CHECK((jy->flags & Burial) == 0);
    CHECK((jy->flags & Shield) != 0);
}

TEST_CASE("Cable finder filters by cores, cross-section and properties") {
    Query q;
    q.cores = 4;
    q.cs = 1.5;
    q.pe = PeMode::With;
    q.text = "JZ-500";
    auto hits = find(q);
    REQUIRE_FALSE(hits.empty());
    CHECK(std::any_of(hits.begin(), hits.end(), [](const Hit& h) { return hasArt(h, "10093"); }));
    for (const auto& h : hits) {
        for (const auto& m : h.matches) {
            CHECK(m.cores == 4);
            CHECK(m.pe);
            CHECK(m.cs == Approx(1.5));
        }
    }

    // UV filter: every hit must be UV-resistant, JZ-500 (indoor) must drop out
    q.required = Uv;
    for (const auto& h : find(q)) CHECK((h.product->flags & Uv) != 0);
    CHECK_FALSE(std::any_of(find(q).begin(), find(q).end(), [&](const Hit& h) { return h.product == byName("HELU", "JZ-500", 32); }));

    // Article number search
    Query a;
    a.text = "1135304";
    hits = find(a);
    REQUIRE(hits.size() == 1);
    REQUIRE(hits.front().matches.size() == 1);
    CHECK(hits.front().matches.front().spec == "4G1,5");

    // Signal cables, screened, paired, at least 4 cores
    Query s;
    s.use = Use::Signal;
    s.cores = 4;
    s.coresAtLeast = true;
    s.required = Shield | Paired;
    hits = find(s);
    CHECK(hits.size() >= 20);
    for (const auto& h : hits) {
        CHECK((h.product->flags & Shield) != 0);
        CHECK(h.product->cat != Cat::power);
        for (const auto& m : h.matches) CHECK(m.cores >= 4);
    }

    // Radiation resistance (ionising radiation) and low temperature
    Query r;
    r.minRadMrad = 100;
    r.needMinTemp = -40;
    for (const auto& h : find(r)) {
        CHECK(h.product->radMrad >= 100);
        CHECK(h.product->tMin <= -40);
    }

    // KNX/EIB found via the page keywords
    Query k;
    k.text = "knx";
    CHECK(find(k).size() >= 2);
}

TEST_CASE("Cable finder calculator lists hits as messages") {
    const auto* c = findCalculator("cable_finder");
    REQUIRE(c);
    Inputs in = defaultInputs(*c);
    in.set("cores", 5);
    in.set("cs", 2.5);
    in.setChoice("pe", "with");
    in.setChoice("fire", "hf");
    const auto r = evaluate(*c, in, {});
    CHECK_FALSE(r.hasError());
    CHECK(r.values.at("count") >= 5);
    CHECK(std::count_if(r.messages.begin(), r.messages.end(), [](const Message& m) { return m.severity == Severity::Info; }) >= 5);
}

TEST_CASE("Cable finder sizes the cross-section from power or current") {
    const auto* c = findCalculator("cable_finder");
    REQUIRE(c);
    // 11 kW motor, 3~ 400 V, cos φ 0,85, η 0,9: I_B = 11000 / (√3 · 400 · 0,85 · 0,9) = 20,75 A
    // method C, PVC, 3 loaded: 2,5 mm² → 24 A ≥ I_B, but ΔU(60 m, 2,5 mm²) > 3 % → 4 mm²
    Inputs in = defaultInputs(*c);
    in.setChoice("load", "power");
    in.set("P", 11);
    in.setChoice("sys", "ac3");
    in.set("U", 400);
    in.set("cosphi", 0.85);
    in.set("eta", 0.9);
    in.setChoice("nconductor", "no");
    in.set("L", 60);
    auto r = evaluate(*c, in, {});
    REQUIRE_FALSE(r.hasError());
    CHECK(r.values.at("IB") == Approx(20.75).margin(0.01));
    CHECK(r.values.at("Areq") == Approx(4.0));
    CHECK(r.texts.at("decisive").de == "Spannungsfall");
    CHECK(r.values.at("count") >= 20);

    // short line: ampacity decides (2,5 mm²); found variants are 4 G 2,5
    in.set("L", 10);
    r = evaluate(*c, in, {});
    CHECK(r.values.at("Areq") == Approx(2.5));
    CHECK(r.texts.at("decisive").de == "Strombelastbarkeit");

    // current input, single phase: 3 G, smallest fitting variant of each type
    Query q;
    q.cores = 3;
    q.pe = PeMode::With;
    q.csMin = 2.5;
    q.smallestOnly = true;
    q.text = "JZ-500";
    const auto hits = find(q);
    REQUIRE_FALSE(hits.empty());
    for (const auto& h : hits) {
        for (const auto& m : h.matches) {
            CHECK(m.cs >= 2.5);
            CHECK(m.cs == Approx(h.matches.front().cs));
        }
    }
    CHECK(std::any_of(hits.begin(), hits.end(), [](const Hit& h) { return hasArt(h, "10125") || h.matches.front().cs == Approx(2.5); }));
}
