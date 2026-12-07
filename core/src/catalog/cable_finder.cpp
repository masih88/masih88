// Cable finder (v1.13): search the HELU/LAPP catalog database by cores, cross-section and properties.
#include <algorithm>
#include <cmath>

#include "catalog/helpers.hpp"
#include "elc/cabledb.hpp"
#include "elc/formulas/cables.hpp"
#include "elc/formulas/electrical.hpp"

namespace elc::catalog {

// defined in cables.cpp
cables::Insulation cableInsulation(const std::string& v);
cables::Method cableMethod(const std::string& v);
cables::Arrangement cableArrangement(const std::string& v);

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
        "Auslegung nach Leistung oder Strom: I_B = P / (k · U · cos φ · η) mit k = √3 (3~) bzw. 1; kleinster Kupferquerschnitt "
        "mit I_z = I_z0 · f_T · f_G ≥ I_B und ΔU ≤ ΔU_max (wie im Rechner „Leitungsdimensionierung“). Aderzahl aus dem Netz: "
        "1~/DC 3 G, 3~ mit N 5 G, ohne N 4 G. Danach werden je Kabeltyp die kleinste passende Ausführung (Querschnitt ≥ "
        "Mindestquerschnitt) und die Artikelnummer gezeigt. Belastbarkeit Kupfer nach IEC 60364-5-52 Anhang B "
        "(DIN VDE 0298-4, NIN 5.2.3) – gegen gültige Ausgabe prüfen; für Schleppketten- und Sonderleitungen gelten oft "
        "Herstellerwerte.\n"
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
        "Sizing by power or current: I_B = P / (k · U · cos φ · η) with k = √3 (3~) or 1; smallest copper cross-section with "
        "I_z = I_z0 · f_T · f_G ≥ I_B and ΔU ≤ ΔU_max (as in “Cable sizing”). Cores from the system: 1~/DC 3 G, 3~ with N "
        "5 G, without N 4 G. Each cable type then shows its smallest fitting variant (area ≥ minimum) with article number. "
        "Copper ampacity per IEC 60364-5-52 Annex B (DIN VDE 0298-4, NIN 5.2.3) – check against the edition in force; "
        "drag-chain and special cables often have manufacturer values.\n"
        "Properties were read automatically from the catalog text – always check the current datasheet before ordering "
        "(the PDF page is shown with each hit)."};
    c.inputs = {
        Num::choice("load", {"Kabel auslegen nach", "Size the cable by"},
                    {{"off", {"– (Querschnitt selbst angeben)", "– (enter cross-section yourself)"}},
                     {"current", {"Strom I_B", "Current I_B"}},
                     {"power", {"Leistung P", "Power P"}}},
                    "off")
            .startsSection({"Leistung / Strom", "Power / current"})
            .withHint({"berechnet den Mindestquerschnitt nach Belastbarkeit und Spannungsfall",
                       "computes the minimum cross-section by ampacity and voltage drop"}),
        Num::number("P", {"Leistung P", "Power P"}, "kW", 5.5).positive().showIf("load", {"power"})
            .withHint({"Wirkleistung; bei Motoren Wellenleistung mit η", "active power; for motors shaft power with η"}),
        Num::number("I", {"Betriebsstrom I_B", "Design current I_B"}, "A", 16).positive().showIf("load", {"current"}),
        Num::choice("sys", {"Netz", "System"}, systemOptions(), "ac3").showIf("load", {"current", "power"}),
        Num::number("U", {"Nennspannung U", "Nominal voltage U"}, "V", 400).positive().showIf("load", {"current", "power"})
            .withHint({"3~ 400 V (CH/DE), 1~ 230 V, DC 24 V", "3~ 400 V, 1~ 230 V, DC 24 V"}),
        InputDef(cosPhiInput(0.9)).showIf("load", {"power"}),
        Num::number("eta", {"Wirkungsgrad η (Motor)", "Efficiency η (motor)"}, "", 1).rangeExclusiveMin(0, 1)
            .showIf("load", {"power"}),
        Num::choice("nconductor", {"Neutralleiter N (3~)", "Neutral N (3~)"},
                    {{"yes", {"mit N → 5 Adern (5 G …)", "with N → 5 cores (5 G …)"}},
                     {"no", {"ohne N (Motor) → 4 Adern (4 G …)", "without N (motor) → 4 cores (4 G …)"}}},
                    "yes")
            .showIf("load", {"current", "power"}),
        Num::number("L", {"Leitungslänge (einfach)", "Cable length (one way)"}, "m", 30).positive()
            .showIf("load", {"current", "power"}),
        Num::number("dUmax", {"Zul. Spannungsfall ΔU max", "Permitted voltage drop ΔU max"}, "%", 3).positive()
            .showIf("load", {"current", "power"}).withHint({"DE typ. 3 %, CH 4 %", "DE typ. 3 %, CH 4 %"}),
        Num::choice("method", {"Verlegeart", "Installation method"}, cableMethodOptions(), "C")
            .showIf("load", {"current", "power"}),
        Num::choice("ins", {"Isolierung (Belastbarkeit)", "Insulation (ampacity)"}, cableInsulationOptions(), "pvc")
            .showIf("load", {"current", "power"}),
        Num::number("Ta", {"Umgebungstemperatur θ_a", "Ambient temperature θ_a"}, "°C", 30).range(-30, 85)
            .showIf("load", {"current", "power"}),
        Num::choice("arr", {"Häufung – Anordnung", "Grouping – arrangement"}, cableArrangementOptions(), "bunched")
            .showIf("load", {"current", "power"}),
        Num::number("n", {"Anzahl Stromkreise in Häufung", "Number of grouped circuits"}, "", 1).range(1, 50)
            .showIf("load", {"current", "power"}),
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
            .withHint({"leer = beliebig (bei Auslegung: aus dem Netz); Paare: 2 Adern je Paar",
                       "empty = any (when sizing: from the system); pairs: 2 cores per pair"}),
        Num::choice("coresMode", {"Aderzahl", "Cores"},
                    {{"exact", {"genau", "exactly"}}, {"min", {"mindestens (Reserve)", "at least (spare)"}}}, "exact"),
        Num::number("cs", {"Querschnitt", "Cross-section"}, "mm²", kNaN).opt().positive().showIf("load", {"off"})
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
        Out::number("IB", {"Betriebsstrom I_B", "Design current I_B"}, "A", 1),
        Out::number("Areq", {"Mindestquerschnitt Cu", "Minimum cross-section Cu"}, "mm²", 1).primary()
            .abbrev({"Querschnitt", "Area"}),
        Out::number("Iz", {"Belastbarkeit I_z (bei diesem Querschnitt)", "Current capacity I_z (at this area)"}, "A", 1),
        Out::number("dU", {"Spannungsfall", "Voltage drop"}, "%", 2),
        Out::text("decisive", {"Maßgebend", "Decisive"}),
        Out::number("count", {"Passende Kabeltypen", "Matching cable types"}, "", 0).primary().abbrev({"Typen", "Types"}),
        Out::number("variants", {"Passende Ausführungen", "Matching variants"}, "", 0),
        Out::text("best", {"Erster Treffer", "First hit"}).primary().abbrev({"Treffer", "Hit"}),
        Out::text("article", {"Art.-Nr. (erster Treffer)", "Article no. (first hit)"}),
    };
    c.keywords = {"kabel", "leitung", "leistung", "strom", "querschnitt", "kw", "ampere", "kabelfinder", "kabelauswahl", "kabeltyp", "helu", "helukabel", "lapp", "ölflex", "olflex",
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

        // ---- sizing from current or power (IEC 60364-5-52 / DIN VDE 0298-4, copper) ----
        const auto& load = in.choice("load");
        if (load == "current" || load == "power") {
            using namespace elc::cables;
            const auto sys = parseSystem(in.choice("sys"));
            const double U = in.num("U");
            const double cosPhi = (sys == System::DC || !in.has("cosphi")) ? 1.0 : in.num("cosphi");
            double IB = 0;
            if (load == "power") {
                IB = elc::electrical::operatingCurrent(sys, U, in.num("P") * 1000.0, 1.0, 1.0, cosPhi, in.num("eta"));
            } else {
                IB = in.num("I");
            }
            const auto ins = cableInsulation(in.choice("ins"));
            const auto method = cableMethod(in.choice("method"));
            const double fT = ambientFactor(ins, method, in.num("Ta"));
            const double fG = groupingFactor(cableArrangement(in.choice("arr")), static_cast<int>(std::lround(in.num("n"))));
            if (fT <= 0.0) {
                throw CalcError({"Umgebungstemperatur liegt über der zulässigen Leitertemperatur.",
                                 "Ambient temperature exceeds the permitted conductor temperature."});
            }
            const int loaded = sys == System::AC3 ? 3 : 2;
            const double rho = resistivity(Material::Cu, maxConductorTemp(ins));
            const double x = 0.08e-3;
            const double L = in.num("L");
            const double Avd = requiredArea(sys, L, IB, rho, cosPhi, x, in.num("dUmax") / 100.0 * U);
            std::optional<double> Aamp;
            std::optional<double> A;
            for (const double a : kAmpacityAreas) {
                const double Iz = baseAmpacity(ins, method, loaded, a).value() * fT * fG;
                if (!Aamp && Iz >= IB) Aamp = a;
                if (Iz >= IB && a >= Avd * (1.0 - 1e-9)) {
                    A = a;
                    r.set("Iz", Iz);
                    break;
                }
            }
            r.set("IB", IB);
            if (!A) {
                r.error({"Kein Kupferquerschnitt bis 300 mm² reicht (Belastbarkeit/Spannungsfall) – Parallelkabel, andere "
                         "Verlegeart oder höheren Spannungsfall prüfen.",
                         "No copper cross-section up to 300 mm² is sufficient (ampacity/voltage drop) – consider parallel "
                         "cables, another installation method or a higher voltage drop."});
                return r;
            }
            r.set("Areq", *A);
            r.set("dU", voltageDrop(sys, L, IB, *A, rho, cosPhi, x) / U * 100.0);
            const bool byVd = !Aamp || *A > *Aamp;
            r.setText("decisive", byVd ? Text{"Spannungsfall", "Voltage drop"} : Text{"Strombelastbarkeit", "Current capacity"});
            q.csMin = *A;
            q.smallestOnly = true;
            if (q.cores == 0) {
                q.cores = sys == System::AC3 ? (in.choice("nconductor") == "no" ? 4 : 5) : 3;  // L(+L+L)(+N)+PE
                q.coresAtLeast = false;
            }
            if (q.pe == PeMode::Any) q.pe = PeMode::With;
            if (q.use == Use::Any) q.use = Use::Power;
            q.excluded |= Alu;  // ampacity tables are for copper
            r.info(cat(Text{"Auslegung: I_B = ", "Sizing: I_B = "}, numText(IB, 1, "A"),
                       Text{" → mindestens Cu ", " → at least Cu "}, numText(*A, 1, "mm²"),
                       Text{" (I_z0 · f_T · f_G ≥ I_B, f_T = ", " (I_z0 · f_T · f_G ≥ I_B, f_T = "}, numText(fT, 2),
                       Text{", f_G = ", ", f_G = "}, numText(fG, 2), Text{"; ΔU ≤ ", "; ΔU ≤ "},
                       numText(in.num("dUmax"), 1, "%"), Text{"). Gesucht: ", "). Searching: "},
                       Text{std::to_string(q.cores) + (q.pe == PeMode::With ? " G " : " × ") + "≥ " +
                            formatNumber(*A, 1, Lang::De) + " mm²",
                            std::to_string(q.cores) + (q.pe == PeMode::With ? " G " : " × ") + "≥ " +
                            formatNumber(*A, 1, Lang::En) + " mm²"},
                       Text{". Schutzorgan und Abschaltbedingung mit „Leitungsdimensionierung“ prüfen.",
                            ". Check protective device and disconnection with “Cable sizing”."}));
        }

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
        const bool variantFilter = q.cores > 0 || q.cs > 0 || q.csMin > 0 || q.pe != PeMode::Any || !q.text.empty();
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
