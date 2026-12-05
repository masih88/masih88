// Cable finder (v1.13): search the HELU/LAPP catalog database by cores, cross-section and properties.
#include <algorithm>
#include <cmath>

#include "catalog/helpers.hpp"
#include "elc/cabledb.hpp"

namespace elc::catalog {

namespace {

using namespace elc::cabledb;

const Text kYes{"ja", "yes"};
const Text kAny{"egal", "any"};

InputDef yesAny(std::string id, Text label, Text yes = kYes) {
    return Num::choice(std::move(id), std::move(label), {{"any", kAny}, {"yes", std::move(yes)}}, "any");
}

Use useOf(const std::string& v) {
    static const std::vector<std::pair<std::string, Use>> map{
        {"signal", Use::Signal}, {"power", Use::Power},     {"control", Use::Control}, {"data", Use::Data},
        {"bus", Use::Bus},       {"ethernet", Use::Ethernet}, {"fiber", Use::Fiber},   {"motor", Use::Motor},
        {"encoder", Use::Encoder}, {"single", Use::Single}, {"mv", Use::Mv},           {"thermo", Use::Thermo},
        {"telecom", Use::Telecom}, {"coax", Use::Coax}};
    for (const auto& [k, u] : map) {
        if (k == v) return u;
    }
    return Use::Any;
}

std::string join(const std::vector<std::string>& parts, const char* sep) {
    std::string s;
    for (const auto& p : parts) s += (s.empty() ? "" : sep) + p;
    return s;
}

std::string range(int lo, int hi, const char* unit) {
    if (lo == hi) return std::to_string(lo) + unit;
    return std::to_string(lo) + "–" + std::to_string(hi) + unit;
}

std::string csRange(double lo, double hi, Lang l) {
    const auto f = [l](double v) { return formatNumber(v, v < 1 ? 2 : (v < 10 ? 1 : 0), l); };
    if (std::abs(lo - hi) < 1e-9) return f(lo) + " mm²";
    return f(lo) + "–" + f(hi) + " mm²";
}

std::string tempText(const Product& p) {
    if (p.tMin == kNoTemp && p.tMax == kNoTemp) return {};
    std::string s = p.tMin == kNoTemp ? "?" : std::to_string(p.tMin);
    s += " … +" + (p.tMax == kNoTemp ? std::string("?") : std::to_string(p.tMax)) + " °C";
    return s;
}

/// One hit as a readable block (shown as an info message)
Text hitText(int no, const Hit& h, bool variantFilter) {
    const Product& p = *h.product;
    const Text cat = catName(p.cat);
    Text t{std::to_string(no) + ") " + p.maker + " " + p.name + " – " + cat.de,
           std::to_string(no) + ") " + p.maker + " " + p.name + " – " + cat.en};
    if (p.sub[0] != '\0' && std::string(p.sub) != p.name) {
        t.de += "\n   " + std::string(p.sub);
        t.en += "\n   " + std::string(p.sub);
    }
    // variants
    if (variantFilter) {
        std::vector<std::string> v;
        for (std::size_t i = 0; i < h.matches.size() && i < 4; ++i) {
            v.push_back(specText(h.matches[i]) + " → Art.-Nr. " + h.matches[i].art);
        }
        std::string more = h.matches.size() > 4 ? " (+" + std::to_string(h.matches.size() - 4) + ")" : "";
        t.de += "\n   Passend: " + join(v, "; ") + more;
        t.en += "\n   Matching: " + join(v, "; ") + more;
    } else {
        int cmin = 1000, cmax = 0;
        double smin = 1e9, smax = 0;
        for (const auto& v : h.matches) {
            cmin = std::min(cmin, v.cores);
            cmax = std::max(cmax, v.cores);
            smin = std::min(smin, v.cs);
            smax = std::max(smax, v.cs);
        }
        t.de += "\n   " + range(cmin, cmax, " Adern") + ", " + csRange(smin, smax, Lang::De) + " (" +
                std::to_string(h.matches.size()) + " Ausführungen)";
        t.en += "\n   " + range(cmin, cmax, " cores") + ", " + csRange(smin, smax, Lang::En) + " (" +
                std::to_string(h.matches.size()) + " variants)";
    }
    std::vector<std::string> data;
    if (p.volt[0] != '\0') data.emplace_back(p.volt);
    if (const auto tt = tempText(p); !tt.empty()) data.push_back(tt);
    if (p.sheath[0] != '\0') data.emplace_back(p.sheath);
    if (p.cpr[0] != '\0') data.push_back(std::string("CPR ") + p.cpr);
    const Text flags = flagText(p.flags, p.radMrad);
    t.de += "\n   " + join(data, " · ") + (flags.de.empty() ? "" : " · " + flags.de);
    t.en += "\n   " + join(data, " · ") + (flags.en.empty() ? "" : " · " + flags.en);
    t.de += "\n   Quelle: " + std::string(p.source) + ", PDF-Seite " + std::to_string(p.page);
    t.en += "\n   Source: " + std::string(p.source) + ", PDF page " + std::to_string(p.page);
    if (p.also[0] != '\0') {
        t.de += " (auch " + std::string(p.also) + ")";
        t.en += " (also " + std::string(p.also) + ")";
    }
    return t;
}

Calculator cableFinder() {
    Calculator c;
    c.id = "cable_finder";
    c.category = "electrical";
    c.title = {"Kabelfinder (HELU/LAPP)", "Cable finder (HELU/LAPP)"};
    c.summary = {"Kabel nach Aderzahl, Querschnitt und Eigenschaften finden – mit Artikelnummer und Katalogseite",
                 "Find cables by cores, cross-section and properties – with article number and catalog page"};
    c.description = {
        "Datenbank aus den Herstellerkatalogen HELU „Kabel, Leitungen & Zubehör“ (KL&Z 27), HELUCHAIN Kettenleitungen, "
        "HELU Aluminiumkabel und LAPP Main Catalogue 2026 (rund 830 Typen, 25 000 Ausführungen). Aderzahl = alle Leiter "
        "einschließlich Schutzleiter; G = mit grün-gelbem Schutzleiter, x = ohne. Paarige Leitungen (n × 2 × q) zählen 2 Adern je Paar. "
        "Bei Fernmeldekabeln (J-Y(St)Y …) ist der Wert der Leiterdurchmesser in mm.\n"
        "UV-Beständigkeit: „UV-/witterungsbeständig“ meint Sonnenlicht im Freien (Prüfung z. B. nach DIN EN ISO 4892-2). "
        "Ionisierende Strahlung in Laboren, Medizintechnik oder Kerntechnik ist etwas anderes: dafür die "
        "Strahlenbeständigkeit in Mrad wählen (1 Mrad = 10 kGy = 10⁶ cJ/kg; PVC typ. 80 Mrad, PUR typ. 100 Mrad). "
        "UV-C-Entkeimungslampen sind in den Katalogen nicht bewertet – Hersteller fragen.\n"
        "Brandverhalten: flammwidrig = keine Brandweiterleitung am Einzelkabel (IEC 60332-1); halogenfrei = keine "
        "korrosiven Brandgase (IEC 60754); CPR-Klasse nach EN 50575 (Aca beste … Fca); Funktionserhalt = E30/E90, FE180.\n"
        "Die Eigenschaften wurden automatisch aus dem Katalogtext gelesen – vor der Bestellung immer das aktuelle "
        "Datenblatt prüfen (PDF-Seite steht beim Treffer).",
        "Database built from the manufacturer catalogs HELU “Cables, wires & accessories” (KL&Z 27), HELUCHAIN chain cables, "
        "HELU aluminium cables and LAPP Main Catalogue 2026 (about 830 types, 25 000 variants). Cores = all conductors "
        "including the protective conductor; G = with green-yellow conductor, x = without. Paired cables (n × 2 × q) count 2 "
        "cores per pair. For telecom cables (J-Y(St)Y …) the value is the conductor diameter in mm.\n"
        "UV resistance: “UV/weather-resistant” means sunlight outdoors (tested e.g. to EN ISO 4892-2). Ionising radiation in "
        "laboratories, medical or nuclear facilities is different: choose the radiation resistance in Mrad "
        "(1 Mrad = 10 kGy = 10⁶ cJ/kg; PVC typ. 80 Mrad, PUR typ. 100 Mrad). UV-C germicidal lamps are not rated in the "
        "catalogs – ask the manufacturer.\n"
        "Fire behaviour: flame-retardant = no flame propagation on a single cable (IEC 60332-1); halogen-free = no corrosive "
        "fire gases (IEC 60754); CPR class to EN 50575 (Aca best … Fca); circuit integrity = E30/E90, FE180.\n"
        "Properties were read automatically from the catalog text – always check the current datasheet before ordering "
        "(the PDF page is shown with each hit)."};
    c.inputs = {
        Num::choice("use", {"Einsatz", "Use"},
                    {{"any", {"alle Kabel", "all cables"}},
                     {"signal", {"Signal: Sensoren, Meldungen, Steuersignale", "Signal: sensors, alarms, control signals"}},
                     {"power", {"Leistung / Energie", "Power / energy"}},
                     {"control", {"Steuerleitung (Signal + Leistung)", "Control cable (signal + power)"}},
                     {"data", {"Daten-/Elektronikleitung (LiYCY …)", "Data/electronics cable (LiYCY …)"}},
                     {"bus", {"Busleitung (KNX, Profibus, CAN, RS-485 …)", "Bus cable (KNX, Profibus, CAN, RS-485 …)"}},
                     {"ethernet", {"Ethernet / LAN (Cat.5e–7, PROFINET)", "Ethernet / LAN (Cat.5e–7, PROFINET)"}},
                     {"fiber", {"Lichtwellenleiter", "Fibre optic"}},
                     {"motor", {"Motor-/Servo-/Umrichterleitung", "Motor/servo/VFD cable"}},
                     {"encoder", {"Geberleitung", "Encoder cable"}},
                     {"single", {"Einzelader / Aderleitung", "Single core"}},
                     {"mv", {"Mittelspannung", "Medium voltage"}},
                     {"thermo", {"Thermo-/Ausgleichsleitung", "Thermocouple/compensating cable"}},
                     {"telecom", {"Fernmelde-/Brandmeldekabel", "Telecom/fire alarm cable"}},
                     {"coax", {"Koaxialkabel", "Coaxial cable"}}},
                    "any")
            .startsSection({"Kabel", "Cable"}),
        Num::number("cores", {"Aderzahl (inkl. Schutzleiter)", "Number of cores (incl. PE)"}, "", kNaN).opt().range(1, 1000)
            .withHint({"leer = beliebig; Paare: 2 Adern je Paar", "empty = any; pairs: 2 cores per pair"}),
        Num::choice("coresMode", {"Aderzahl", "Cores"},
                    {{"exact", {"genau", "exactly"}}, {"min", {"mindestens (Reserve)", "at least (spare)"}}}, "exact"),
        Num::number("cs", {"Querschnitt", "Cross-section"}, "mm²", kNaN).opt().positive()
            .withHint({"leer = beliebig", "empty = any"}),
        Num::choice("pe", {"Schutzleiter grün-gelb", "Green-yellow PE"},
                    {{"any", kAny}, {"with", {"mit (G, z. B. 3 G 1,5)", "with (G, e.g. 3 G 1.5)"}},
                     {"without", {"ohne (x, z. B. 3 x 1,5)", "without (x, e.g. 3 x 1.5)"}}},
                    "any"),
        Num::choice("shield", {"Schirm (EMV)", "Screen (EMC)"},
                    {{"any", kAny}, {"yes", {"geschirmt", "screened"}}, {"no", {"ungeschirmt", "unscreened"}}}, "any"),
        Num::choice("motion", {"Verlegung / Bewegung", "Installation / movement"},
                    {{"any", {"fest verlegt / egal", "fixed / any"}},
                     {"flex", {"flexibel (feindrähtig)", "flexible (fine-stranded)"}},
                     {"chain", {"Schleppkette (dauernd bewegt)", "Drag chain (continuous flexing)"}},
                     {"torsion", {"Torsion (Roboter, Windkraft)", "Torsion (robots, wind)"}}},
                    "any"),
        yesAny("paired", {"paarverseilt (Daten/Analog)", "twisted pairs (data/analog)"}),
        Num::choice("uv", {"UV / Witterung (im Freien)", "UV / weather (outdoors)"},
                    {{"any", kAny},
                     {"uv", {"UV- & witterungsbeständig (Sonne)", "UV & weather-resistant (sunlight)"}},
                     {"outdoor", {"für im Freien zugelassen (ggf. geschützt)", "approved outdoors (possibly protected)"}}},
                    "any")
            .startsSection({"Umgebung", "Environment"}),
        Num::choice("rad", {"Strahlenbeständigkeit (Labor, Medizin, Kerntechnik)", "Radiation resistance (lab, medical, nuclear)"},
                    {{"any", kAny}, {"20", {"≥ 20 Mrad (200 kGy)", "≥ 20 Mrad (200 kGy)"}},
                     {"80", {"≥ 80 Mrad (800 kGy)", "≥ 80 Mrad (800 kGy)"}},
                     {"100", {"≥ 100 Mrad (1 MGy)", "≥ 100 Mrad (1 MGy)"}},
                     {"200", {"≥ 200 Mrad (2 MGy)", "≥ 200 Mrad (2 MGy)"}},
                     {"500", {"≥ 500 Mrad (5 MGy)", "≥ 500 Mrad (5 MGy)"}}},
                    "any")
            .withHint({"ionisierende Strahlung, nicht Sonnen-UV", "ionising radiation, not solar UV"}),
        yesAny("oil", {"ölbeständig", "oil-resistant"}),
        yesAny("burial", {"Erdverlegung", "Direct burial"}),
        yesAny("water", {"Wasser / feucht (AD8, längswasserdicht …)", "Water / wet (AD8, water-tight …)"}),
        Num::number("tlow", {"Tiefste Temperatur am Einsatzort", "Lowest temperature on site"}, "°C", kNaN).opt().range(-80, 50),
        Num::number("thigh", {"Höchste Temperatur am Leiter/Umgebung", "Highest temperature (conductor/ambient)"}, "°C", kNaN)
            .opt().range(0, 400),
        yesAny("chem", {"Reinraum / Lebensmittel", "Clean room / food"}),
        yesAny("armour", {"Stahlgeflecht / armiert (Nagetiere, Mechanik)", "Steel braid / armoured (rodents, mechanics)"}),
        Num::choice("fire", {"Brandverhalten", "Fire behaviour"},
                    {{"any", kAny}, {"flame", {"flammwidrig", "flame-retardant"}},
                     {"hf", {"halogenfrei + flammwidrig", "halogen-free + flame-retardant"}},
                     {"fe", {"Funktionserhalt (E30/E90, FE180)", "Circuit integrity (E30/E90, FE180)"}}},
                    "any")
            .startsSection({"Brandschutz & Zulassungen", "Fire & approvals"}),
        Num::choice("cpr", {"CPR-Klasse mindestens (EN 50575)", "CPR class at least (EN 50575)"},
                    {{"any", kAny}, {"Eca", {"Eca", "Eca"}}, {"Dca", {"Dca", "Dca"}}, {"Cca", {"Cca", "Cca"}},
                     {"B2ca", {"B2ca", "B2ca"}}},
                    "any"),
        yesAny("ul", {"UL/CSA-Zulassung (Export USA/Kanada)", "UL/CSA approval (USA/Canada)"}),
        yesAny("ex", {"Ex / eigensichere Stromkreise", "Ex / intrinsically safe circuits"}),
        Num::choice("volt", {"Nennspannung mindestens", "Rated voltage at least"},
                    {{"any", kAny}, {"500", {"300/500 V", "300/500 V"}}, {"750", {"450/750 V", "450/750 V"}},
                     {"1000", {"0,6/1 kV", "0.6/1 kV"}}, {"6000", {"Mittelspannung ≥ 6 kV", "medium voltage ≥ 6 kV"}}},
                    "any"),
        Num::choice("conductor", {"Leiter", "Conductor"},
                    {{"any", kAny}, {"cu", {"Kupfer", "copper"}}, {"al", {"Aluminium", "aluminium"}}}, "any"),
        Num::choice("sheath", {"Mantelwerkstoff", "Sheath material"},
                    {{"any", kAny}, {"PVC", {"PVC", "PVC"}}, {"PUR", {"PUR (abriebfest)", "PUR (abrasion-resistant)"}},
                     {"FRNC", {"FRNC/LSOH (halogenfrei)", "FRNC/LSOH (halogen-free)"}}, {"TPE", {"TPE", "TPE"}},
                     {"Gummi", {"Gummi/EPR", "rubber/EPR"}}, {"Silikon", {"Silikon", "silicone"}},
                     {"PTFE", {"PTFE/FEP", "PTFE/FEP"}}, {"PE", {"PE", "PE"}}},
                    "any")
            .startsSection({"Hersteller & Suche", "Manufacturer & search"}),
        Num::choice("maker", {"Hersteller", "Manufacturer"},
                    {{"any", {"HELU und LAPP", "HELU and LAPP"}}, {"HELU", {"HELU", "HELU"}}, {"LAPP", {"LAPP", "LAPP"}}}, "any"),
        Num::text("text", {"Name / Art.-Nr. enthält", "Name / article no. contains"}, "")
            .withHint({"z. B. ÖLFLEX, LiYCY, JZ-500, 10014", "e.g. ÖLFLEX, LiYCY, JZ-500, 10014"}),
        Num::number("max", {"Treffer anzeigen (max.)", "Hits to show (max.)"}, "", 15).range(1, 100),
    };
    c.outputs = {
        Out::number("count", {"Passende Kabeltypen", "Matching cable types"}, "", 0).primary().abbrev({"Typen", "Types"}),
        Out::number("variants", {"Passende Ausführungen", "Matching variants"}, "", 0),
        Out::text("best", {"Erster Treffer", "First hit"}).primary().abbrev({"Treffer", "Hit"}),
        Out::text("article", {"Art.-Nr. (erster Treffer)", "Article no. (first hit)"}),
    };
    c.keywords = {"kabel", "leitung", "kabelfinder", "kabelauswahl", "kabeltyp", "helu", "helukabel", "lapp", "ölflex", "olflex",
                  "unitronic", "etherline", "steuerleitung", "signalkabel", "leistungskabel", "geschirmt", "schirm",
                  "schutzleiter", "uv", "strahlung", "strahlenbeständig", "halogenfrei", "flammwidrig", "schleppkette",
                  "liycy", "jz-500", "artikelnummer", "cable finder", "cable selection", "screened", "drag chain",
                  "halogen-free", "radiation", "outdoor"};
    c.compute = [](const Inputs& in, const Context&) {
        Result r;
        Query q;
        q.use = useOf(in.choice("use"));
        if (const auto n = in.maybe("cores")) q.cores = static_cast<int>(std::lround(*n));
        q.coresAtLeast = in.choice("coresMode") == "min";
        if (const auto a = in.maybe("cs")) q.cs = *a;
        const auto& pe = in.choice("pe");
        q.pe = pe == "with" ? PeMode::With : (pe == "without" ? PeMode::Without : PeMode::Any);
        const auto& sh = in.choice("shield");
        if (sh == "yes") q.required |= Shield;
        if (sh == "no") q.excluded |= Shield;
        const auto& mo = in.choice("motion");
        q.motion = mo == "flex" ? Motion::Flexible : mo == "chain" ? Motion::Chain : mo == "torsion" ? Motion::Torsion : Motion::Any;
        if (in.choice("paired") == "yes") q.required |= Paired;
        if (in.choice("uv") == "uv") q.required |= Uv;
        if (in.choice("uv") == "outdoor") q.required |= Outdoor;
        if (in.choice("rad") != "any") q.minRadMrad = parseNumber(in.choice("rad")).value_or(0);
        if (in.choice("oil") == "yes") q.required |= Oil;
        if (in.choice("burial") == "yes") q.required |= Burial;
        if (in.choice("water") == "yes") q.required |= Water;
        if (const auto t = in.maybe("tlow")) q.needMinTemp = static_cast<int>(std::floor(*t));
        if (const auto t = in.maybe("thigh")) q.needMaxTemp = static_cast<int>(std::ceil(*t));
        if (in.choice("armour") == "yes") q.required |= Armour;
        const auto& fire = in.choice("fire");
        if (fire == "flame") q.required |= Flame;
        if (fire == "hf") q.required |= Flame | HalogenFree;
        if (fire == "fe") q.required |= FireProof;
        if (in.choice("cpr") != "any") q.cprMax = in.choice("cpr");
        if (in.choice("ul") == "yes") q.required |= Ul;
        if (in.choice("ex") == "yes") q.required |= Intrinsic;
        if (in.choice("volt") != "any") q.minVoltage = static_cast<int>(parseNumber(in.choice("volt")).value_or(0));
        if (in.choice("conductor") == "al") q.required |= Alu;
        if (in.choice("conductor") == "cu") q.excluded |= Alu;
        if (in.choice("sheath") != "any") q.sheath = in.choice("sheath");
        if (in.choice("maker") != "any") q.maker = in.choice("maker");
        q.text = in.text("text");

        auto hits = find(q);
        if (in.choice("chem") == "yes") {
            hits.erase(std::remove_if(hits.begin(), hits.end(),
                                      [](const Hit& h) { return (h.product->flags & (Cleanroom | Food)) == 0; }),
                       hits.end());
        }
        std::size_t nVariants = 0;
        for (const auto& h : hits) nVariants += h.matches.size();
        r.set("count", static_cast<double>(hits.size()));
        r.set("variants", static_cast<double>(nVariants));
        if (hits.empty()) {
            r.setText("best", {"kein Treffer", "no match"});
            r.warn({"Keine passende Leitung gefunden – Filter lockern (z. B. Aderzahl „mindestens“, Querschnitt leer, "
                    "Eigenschaft auf „egal“).",
                    "No matching cable – relax the filters (e.g. cores “at least”, empty cross-section, property “any”)."});
            return r;
        }
        const Product& first = *hits.front().product;
        r.setText("best", Text{std::string(first.maker) + " " + first.name});
        r.setText("article", Text{hits.front().matches.front().art + " (" + specText(hits.front().matches.front()) + ")"});
        const bool variantFilter = q.cores > 0 || q.cs > 0 || q.pe != PeMode::Any || !q.text.empty();
        const auto shown = std::min<std::size_t>(hits.size(), static_cast<std::size_t>(std::max(1.0, in.num("max"))));
        for (std::size_t i = 0; i < shown; ++i) r.info(hitText(static_cast<int>(i + 1), hits[i], variantFilter));
        if (shown < hits.size()) {
            r.info({"… " + std::to_string(hits.size() - shown) + " weitere Typen – Filter verfeinern oder „Treffer anzeigen“ erhöhen.",
                    "… " + std::to_string(hits.size() - shown) + " more types – refine the filters or raise “hits to show”."});
        }
        if (q.minRadMrad > 0) {
            r.warn({"Strahlenbeständigkeit gilt für die Gesamtdosis über die Lebensdauer – Dosisleistung und Temperatur mit "
                    "dem Hersteller abstimmen.",
                    "Radiation resistance refers to the total dose over the service life – agree dose rate and temperature "
                    "with the manufacturer."});
        }
        r.warn({"Eigenschaften automatisch aus dem Katalog gelesen – vor Bestellung Datenblatt prüfen.",
                "Properties read automatically from the catalog – check the datasheet before ordering."});
        return r;
    };
    return c;
}

}  // namespace

void addCableFinder(std::vector<Calculator>& out) { out.push_back(cableFinder()); }

}  // namespace elc::catalog
