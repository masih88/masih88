// Cable finder: parsing of the variant lists and the search over the catalog database (cable_db_data.cpp).
#include "elc/cabledb.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

#include "elc/types.hpp"

namespace elc::cabledb {

namespace {

double parseDecimal(std::string_view s) {
    std::string t(s);
    std::replace(t.begin(), t.end(), ',', '.');
    const auto v = parseNumber(t);
    return v ? *v : 0.0;
}

int parseInt(std::string_view s) {
    int v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return v;
        v = v * 10 + (c - '0');
    }
    return v;
}

/// Lower case, umlauts folded, only letters and digits ("ÖLFLEX® CLASSIC 110" -> "olflexclassic110")
std::string fold(std::string_view text) {
    static const std::map<std::string, std::string, std::less<>> repl{{"ä", "a"}, {"ö", "o"}, {"ü", "u"}, {"Ä", "a"},
                                                                       {"Ö", "o"}, {"Ü", "u"}, {"ß", "ss"}};
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        bool done = false;
        for (const auto& [from, to] : repl) {
            if (text.compare(i, from.size(), from) == 0) {
                out += to;
                i += from.size();
                done = true;
                break;
            }
        }
        if (done) continue;
        const auto c = static_cast<unsigned char>(text[i]);
        if (std::isalnum(c) != 0) out += static_cast<char>(std::tolower(c));
        ++i;
    }
    return out;
}

std::vector<std::string> words(std::string_view text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == ' ' || c == ',' || c == ';' || c == '\t') {
            if (!cur.empty()) out.push_back(fold(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(fold(cur));
    out.erase(std::remove(out.begin(), out.end(), std::string()), out.end());
    return out;
}

bool hasFlag(const Product& p, std::uint32_t f) { return (p.flags & f) == f; }

bool useMatches(Use use, Cat c) {
    switch (use) {
        case Use::Any: return true;
        case Use::Signal:
            return c == Cat::control || c == Cat::data || c == Cat::bus || c == Cat::telecom || c == Cat::thermo ||
                   c == Cat::encoder;
        case Use::Power: return c == Cat::power || c == Cat::control || c == Cat::motor || c == Cat::single || c == Cat::mv;
        case Use::Control: return c == Cat::control;
        case Use::Data: return c == Cat::data;
        case Use::Bus: return c == Cat::bus;
        case Use::Ethernet: return c == Cat::ethernet;
        case Use::Fiber: return c == Cat::fiber;
        case Use::Motor: return c == Cat::motor;
        case Use::Encoder: return c == Cat::encoder;
        case Use::Single: return c == Cat::single;
        case Use::Mv: return c == Cat::mv;
        case Use::Thermo: return c == Cat::thermo;
        case Use::Telecom: return c == Cat::telecom;
        case Use::Coax: return c == Cat::coax;
    }
    return true;
}

bool variantMatches(const Query& q, const Variant& v) {
    if (q.cores > 0) {
        if (q.coresAtLeast ? v.cores < q.cores : v.cores != q.cores) return false;
    }
    if (q.cs > 0 && std::abs(v.cs - q.cs) > 0.011 * std::max(1.0, q.cs)) return false;
    if (q.csMin > 0 && v.cs < q.csMin * (1.0 - 1e-6)) return false;
    if (q.pe == PeMode::With && !v.pe) return false;
    if (q.pe == PeMode::Without && v.pe) return false;
    return true;
}

}  // namespace

Variant parseVariant(std::string_view art, std::string_view spec) {
    Variant v;
    v.art = std::string(art);
    v.spec = std::string(spec);
    // parts joined by '+' (e.g. motor cable "3x1,5+3G0,25"): cores add up, cross-section of the first part
    std::size_t start = 0;
    bool first = true;
    while (start <= spec.size()) {
        const auto plus = spec.find('+', start);
        const auto part = spec.substr(start, plus == std::string_view::npos ? std::string_view::npos : plus - start);
        const auto sep = part.find_first_of("xG");
        if (sep != std::string_view::npos) {
            const int n = parseInt(part.substr(0, sep));
            const auto rest = part.substr(sep + 1);
            const auto sep2 = rest.find('x');
            int cores = n;
            double cs = 0;
            if (sep2 != std::string_view::npos && part[sep] == 'x') {  // n x 2 x cs (pairs) or n x 4 x cs (quads)
                cores = n * parseInt(rest.substr(0, sep2));
                cs = parseDecimal(rest.substr(sep2 + 1));
                v.paired = true;
            } else {
                cs = parseDecimal(rest);
            }
            v.cores += cores;
            if (part[sep] == 'G') v.pe = true;
            if (first) v.cs = cs;
        }
        first = false;
        if (plus == std::string_view::npos) break;
        start = plus + 1;
    }
    return v;
}

std::vector<Variant> variants(const Product& p) {
    std::vector<Variant> out;
    std::string_view s(p.variants);
    std::size_t start = 0;
    while (start < s.size()) {
        auto end = s.find(';', start);
        if (end == std::string_view::npos) end = s.size();
        const auto item = s.substr(start, end - start);
        const auto colon = item.find(':');
        if (colon != std::string_view::npos) out.push_back(parseVariant(item.substr(0, colon), item.substr(colon + 1)));
        start = end + 1;
    }
    return out;
}

int cprRank(std::string_view cls) {
    static const char* order[] = {"Aca", "B1ca", "B2ca", "Cca", "Dca", "Eca", "Fca"};
    for (int i = 0; i < 7; ++i) {
        if (cls == order[i]) return i;
    }
    return -1;
}

std::vector<Hit> find(const Query& q) {
    std::vector<Hit> out;
    const auto query = words(q.text);
    const std::string sheath = fold(q.sheath);
    for (const auto& p : products()) {
        if (!useMatches(q.use, p.cat)) continue;
        if (!q.maker.empty() && q.maker != p.maker) continue;
        if (!hasFlag(p, q.required) || (p.flags & q.excluded) != 0) continue;
        switch (q.motion) {
            case Motion::Any: break;
            case Motion::Fixed: break;  // every cable may be installed fixed
            case Motion::Flexible: if (!hasFlag(p, Flexible)) continue; break;
            case Motion::Chain: if (!hasFlag(p, Chain)) continue; break;
            case Motion::Torsion: if (!hasFlag(p, Torsion)) continue; break;
        }
        if (q.minRadMrad > 0 && p.radMrad + 1e-9 < q.minRadMrad) continue;
        if (q.needMinTemp != kNoTemp) {
            const int t = q.motion == Motion::Chain || q.motion == Motion::Torsion || q.motion == Motion::Flexible
                              ? (p.tMinMoved != kNoTemp ? p.tMinMoved : p.tMin)
                              : p.tMin;
            if (t == kNoTemp || t > q.needMinTemp) continue;
        }
        if (q.needMaxTemp != kNoTemp && (p.tMax == kNoTemp || p.tMax < q.needMaxTemp)) continue;
        if (q.minVoltage > 0 && p.uMax < q.minVoltage) continue;
        if (!q.cprMax.empty()) {
            const int r = cprRank(p.cpr);
            if (r < 0 || r > cprRank(q.cprMax)) continue;
        }
        if (!sheath.empty() && fold(p.sheath).find(sheath) == std::string::npos) continue;

        auto all = variants(p);
        if (!query.empty()) {
            const std::string hay = fold(std::string(p.name) + " " + p.sub + " " + p.maker + " " + p.keys + " " + p.chapter);
            bool ok = true;
            std::vector<Variant> byArt;
            for (const auto& w : query) {
                if (hay.find(w) != std::string::npos) continue;
                bool art = false;
                for (const auto& v : all) {
                    if (fold(v.art) == w) {
                        byArt.push_back(v);
                        art = true;
                    }
                }
                if (!art) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            if (!byArt.empty()) all = byArt;
        }
        Hit h;
        h.product = &p;
        for (const auto& v : all) {
            if (variantMatches(q, v)) h.matches.push_back(v);
        }
        if (h.matches.empty()) continue;
        if (q.smallestOnly) {
            double smallest = h.matches.front().cs;
            for (const auto& v : h.matches) smallest = std::min(smallest, v.cs);
            std::erase_if(h.matches, [smallest](const Variant& v) { return v.cs > smallest + 1e-9; });
        }
        out.push_back(std::move(h));
    }
    std::stable_sort(out.begin(), out.end(), [&q](const Hit& a, const Hit& b) {
        if (q.smallestOnly && std::abs(a.matches.front().cs - b.matches.front().cs) > 1e-9) {
            return a.matches.front().cs < b.matches.front().cs;  // best fitting cross-section first
        }
        return fold(a.product->name) < fold(b.product->name);
    });
    return out;
}

Text catName(Cat c) {
    switch (c) {
        case Cat::control: return {"Steuerleitung", "Control cable"};
        case Cat::data: return {"Daten-/Signalleitung", "Data/signal cable"};
        case Cat::bus: return {"Busleitung", "Bus cable"};
        case Cat::ethernet: return {"Ethernet/LAN", "Ethernet/LAN"};
        case Cat::fiber: return {"Lichtwellenleiter", "Fibre optic"};
        case Cat::coax: return {"Koaxialkabel", "Coaxial cable"};
        case Cat::motor: return {"Motor-/Servoleitung", "Motor/servo cable"};
        case Cat::encoder: return {"Geberleitung", "Encoder cable"};
        case Cat::single: return {"Einzelader", "Single core"};
        case Cat::power: return {"Energie-/Starkstromkabel", "Power cable"};
        case Cat::mv: return {"Mittelspannungskabel", "Medium-voltage cable"};
        case Cat::thermo: return {"Thermo-/Ausgleichsleitung", "Thermocouple/compensating cable"};
        case Cat::telecom: return {"Fernmelde-/Brandmeldekabel", "Telecom/fire alarm cable"};
        case Cat::other: return {"Sonstige", "Other"};
    }
    return {"", ""};
}

std::string specText(const Variant& v) {
    std::string s;
    for (char c : v.spec) {
        if (c == 'x') s += " × ";
        else if (c == 'G') s += " G ";
        else if (c == '+') s += " + ";
        else s += c;
    }
    // telecom/bus cables are named by conductor diameter (J-Y(St)Y 2x2x0,8, Profibus 1x2x0,64)
    const bool diameter = v.paired && (std::abs(v.cs - 0.6) < 1e-6 || std::abs(v.cs - 0.64) < 1e-6 ||
                                       std::abs(v.cs - 0.8) < 1e-6 || std::abs(v.cs - 0.9) < 1e-6);
    return s + (diameter ? " mm (Ø)" : " mm²");
}

Text flagText(std::uint32_t f, double radMrad) {
    struct Item {
        std::uint32_t bit;
        const char* de;
        const char* en;
    };
    static const Item items[] = {
        {Shield, "geschirmt", "screened"},
        {Pe, "mit Schutzleiter (G)", "with PE conductor (G)"},
        {Flexible, "flexibel (Kl. 5/6)", "flexible (class 5/6)"},
        {Chain, "schleppkettentauglich", "drag-chain"},
        {Torsion, "torsionsfest", "torsion"},
        {HalogenFree, "halogenfrei", "halogen-free"},
        {Flame, "flammwidrig", "flame-retardant"},
        {Uv, "UV-/witterungsbeständig", "UV/weather-resistant"},
        {Outdoor, "im Freien", "outdoor"},
        {Oil, "ölbeständig", "oil-resistant"},
        {Burial, "erdverlegbar", "direct burial"},
        {Ul, "UL/CSA", "UL/CSA"},
        {Intrinsic, "Ex/eigensicher", "Ex/intrinsically safe"},
        {FireProof, "Funktionserhalt", "circuit integrity"},
        {Cleanroom, "Reinraum", "clean room"},
        {Food, "Lebensmittel/Hygiene", "food/hygienic"},
        {Armour, "armiert/Stahlgeflecht", "armoured/steel braid"},
        {Paired, "paarverseilt", "twisted pairs"},
        {Water, "wasserbeständig", "water-resistant"},
        {Alu, "Aluminiumleiter", "aluminium conductor"},
    };
    Text t{"", ""};
    for (const auto& it : items) {
        if ((f & it.bit) == 0) continue;
        t.de += (t.de.empty() ? "" : ", ") + std::string(it.de);
        t.en += (t.en.empty() ? "" : ", ") + std::string(it.en);
    }
    if (radMrad > 0) {
        const std::string de = formatNumber(radMrad, 0, Lang::De);
        t.de += (t.de.empty() ? "" : ", ") + std::string("strahlenbeständig ") + de + " Mrad";
        t.en += (t.en.empty() ? "" : ", ") + std::string("radiation-resistant ") + de + " Mrad";
    }
    return t;
}

}  // namespace elc::cabledb
