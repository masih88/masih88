#!/usr/bin/env python3
"""Builds the cable finder database (core/src/catalog/cable_db_data.cpp) from manufacturer catalogs.

The PDFs are not part of the repository. Convert them first with
    pdftotext -layout <catalog>.pdf <catalog>.txt
and call
    python3 tools/cabledb/parse_catalogs.py --out core/src/catalog/cable_db_data.cpp \
        helu-main=<HELU Kabel, Leitungen & Zubehör>.txt helu-chain=<HELUCHAIN Kettenleitungen>.txt \
        helu-alu=<HELU Aluminiumkabel>.txt lapp=<LAPP Main Catalogue 2026 EN>.txt

Every product page (technical data + article table) becomes one product with its variants
(article number + "cores x cross-section"); properties are found by keywords in the page text
(German for HELU, English for LAPP) with a simple negation check ("nicht im Freien", "not ...").
Keyword detection is a heuristic – the app tells the user to check the datasheet.
"""
import argparse
import json
import re
import sys
from collections import OrderedDict

SOURCES = {
    "helu-main": ("HELU", "HELU Kabel, Leitungen & Zubehör (KL&Z 27)", "de"),
    "helu-chain": ("HELU", "HELUCHAIN Kettenleitungen Ed. 1.1", "de"),
    "helu-alu": ("HELU", "HELU Aluminiumkabel & -leitungen", "de"),
    "lapp": ("LAPP", "LAPP Main Catalogue 2026 (EN)", "en"),
}

# ---- flags (same bit order as elc::cabledb::Flag in core) ----
FLAGS = ["shield", "pe", "flexible", "chain", "torsion", "halogenfree", "flame", "uv", "outdoor", "oil",
         "burial", "ul", "intrinsic", "fireproof", "cleanroom", "food", "armour", "paired", "water", "alu",
         "cold", "heat", "radiation"]
BIT = {n: 1 << i for i, n in enumerate(FLAGS)}

CATS = ["control", "data", "bus", "ethernet", "fiber", "coax", "motor", "encoder", "single", "power", "mv",
        "thermo", "telecom", "other"]

NEG = re.compile(r"(nicht|kein|keine|not|no|non|ohne|without|bedingt|eingeschränkt|limited|conditionally)\b[^.;•Ⴠ\n]{0,28}$",
                 re.I)
NEG_AFTER = re.compile(r"^[^.;•Ⴠ\n]{0,45}?\b(nicht (zugelassen|geeignet|erlaubt|zulässig)|ungeeignet|not (suitable|permitted|"
                       r"allowed|approved))", re.I)


def has(text, pattern):
    """True if pattern occurs at least once without a negation shortly before or after it
    ("nicht im Freien", "für Erdverlegung nicht zugelassen", "bedingt schleppkettenfähig")."""
    for m in re.finditer(pattern, text, re.I):
        before = text[max(0, m.start() - 34):m.start()]
        after = text[m.end():m.end() + 60]
        if not NEG.search(before) and not NEG_AFTER.search(after):
            return True
    return False


def num(s):
    return float(s.replace(",", "."))


_ONE = (r"(?:\d{1,3}\s*[xX×]\s*[24]\s*[xX×]\s*\d{1,3}(?:[,.]\d{1,3})?"   # pairs/quads: 4 x 2 x 0,5
        r"|\d{1,3}\s*[xXGg×]\s*\d{1,3}(?:[,.]\d{1,3})?)")               # 4 G 1,5 / 2 X0.5
SPEC = r"(" + _ONE + r"(?:\s*\+\s*" + _ONE + r"){0,2})"                   # 3 x 1,5 + 3 G 0,25
ROW = re.compile(r"(?<![\d.,])(\d{4,8}x?)\s+" + SPEC + r"(?![\d,.]*\s*mm\s*[xX])(?=\s|$|\s*(?:mm|rm|re|se|sm|/))")
# energy cables: "  4 x 16 re  23,0  186,0  750,0  32301 …" (cross-section first, article number later)
ROW2 = re.compile(r"^\s{0,12}" + SPEC + r"\s+(?:re|rm|se|sm|rmv|RE|RM|SE|SM)?\b.*?(?<![\d.,])(\d{5,8})(?![\d,.])")
AWG_MM2 = {30: 0.05, 28: 0.08, 26: 0.13, 24: 0.2, 23: 0.25, 22: 0.34, 20: 0.5, 18: 0.82, 16: 1.3, 14: 2.1, 12: 3.3}


def norm_spec(s):
    s = re.sub(r"\s+", "", s).replace("×", "x").replace("X", "x").replace("g", "G").replace(".", ",")
    return s


def parse_spec(spec):
    """'4G1,5' -> (cores, cs, pe, pairs); '3x1,5+3G0,25' -> 6 cores, 1,5 mm² (main conductors)"""
    if "+" in spec:
        parts = [parse_spec(p) for p in spec.split("+")]
        if not all(parts):
            return None
        return sum(p[0] for p in parts), parts[0][1], any(p[2] for p in parts), any(p[3] for p in parts)
    m = re.fullmatch(r"(\d+)x([24])x(\d+(?:,\d+)?)", spec)
    if m:
        n, k, cs = int(m.group(1)), int(m.group(2)), num(m.group(3))
        return n * k, cs, False, True
    m = re.fullmatch(r"(\d+)([xG])(\d+(?:,\d+)?)", spec)
    if m:
        return int(m.group(1)), num(m.group(3)), m.group(2) == "G", False
    return None


def segments(line):
    return [s.strip() for s in re.split(r"\s{3,}", line) if s.strip()]


SIDEBAR = {"ÖLFLEX®", "UNITRONIC®", "ETHERLINE®", "HITRONIC®", "EPIC®", "SKINTOP®", "SILVYN®", "FLEXIMARK®",
           "ACCESSORIES", "APPENDIX", "Info", "TOOLS", "MARKING", "SERVICE"}

GENERIC = re.compile(r"^(erd|steuer|daten|schlauch|mantel|ader|gummi|energie|starkstrom|install|signal|bus|motor|"
                     r"geber|servo|schlepp|ketten|einzel|sicherheits|brandmelde|fernmelde|lift|trommel|spiral|flach|"
                     r"koax|lautsprecher|mikrofon|kamera|video|thermo|ausgleichs|solar|wind|schweiß|heiz)?"
                     r"(kabel|leitung|leitungen|ader|adern)$", re.I)


def name_from_title(title):
    title = re.split(r"\s{3,}", title.strip())[0]
    title = title.split(",")[0]
    out = []
    for tok in title.split():
        bare = tok.strip("()")
        if re.fullmatch(r"[a-zäöüß][a-zäöüß\-]{2,}", bare) and bare not in ("x",):
            break
        if re.search(r"\d\s*/\s*\d.*V$|^\d+(,\d+)?\s*k?V$|°C", tok):
            break
        out.append(tok)
    while out and (GENERIC.match(out[-1]) or (re.search(r"(kabel|leitung|leitungen|adern|vorzugstype|innenmantel)$",
                                                          out[-1], re.I) and not re.search(r"\d|®", out[-1]))):
        out.pop()
    while (len(out) > 1 and re.search(r"(leitungen|kabel)$", out[0], re.I) and not re.search(r"\d|®", out[0])
           and (len(out) > 2 or re.search(r"\d|®|-", out[1]))):
        out.pop(0)
    name = " ".join(out).strip(" -–/")
    return name or title.strip()


# ---------------------------------------------------------------- category
def category(ctx):
    t = ctx.lower()
    rules = [
        ("fiber", r"lichtwellen|lwl|fibre|fiber|helucom|hitronic|pof\b|singlemode|multimode"),
        ("ethernet", r"ethernet|kategorie ?[5-8]|lan-kabel|cat\.? ?[5-8]|profinet|etherline|helukat|ethercat|spe |single pair ethernet"),
        ("mv", r"mittelspannung|medium.voltage|mv-90|mv-105|na?2xs|\b6/10 ?kv|12/20 ?kv|18/30 ?kv"),
        ("coax", r"koax|coax|\brg ?\d|video|hf-kabel"),
        ("encoder", r"geber|encoder|feedback"),
        ("bus", r"\bbus|profibus|can-?bus|canopen|devicenet|interbus|as-?interface|a-bus|rs-?485|knx|eib\b|"
                r"lon\b|safetybus|cc-link|foundation|modbus|bacnet"),
        ("motor", r"servo|motor|\bvfd\b|frequenzumrichter|umrichter|drive"),
        ("thermo", r"ausgleich|thermo(?!plast)|compensating|thermocouple|extension cable"),
        ("telecom", r"fernmelde|brandmelde|j-?y\(st\)y|telecom|fire alarm|telefon|installationskabel"),
        ("data", r"daten|data|tronic|li-?y|liycy|rechner|paar|pair|signal|sensor|lautsprecher|mikrofon|audio"),
        ("single", r"einzelader|aderleitung|single.core|\bh0[57]v-[kur]|\bh0[57]v2-|\bh0[57]z1?-[kur]|\bh0[57]g-|"
                   r"\bsif\b|\bsiff|\blify|\besuy|\bsingle\b"),
        ("mv", r"\b(3,6|6|12|18)/(6|10|20|30) ?kv"),
        ("control", r"steuer|control cable|control and|ölflex|jz-|oz-|jb-|ob-|multiflex|megaflex|purö|kompoflex|"
                    r"multispeed|traycontrol|robust \d|classic"),
        ("power", r"energie|starkstrom|erdkabel|niederspannung|\bnyy|\bnym|nayy|n2xh|installations|power|"
                  r"gummi|rubber|h07rn|h05rn|solar|photovolt|wind|trommel|lift|aluminium|\balu\b|nhxh|kfz|"
                  r"schweiß|welding|heiz"),
        ("control", r"steuer|control|ölflex|jz-|oz-|jb-|ob-|multiflex|megaflex|purö|kompoflex"),
    ]
    for cat, pat in rules:
        if re.search(pat, t):
            return cat
    return "other"


# ---------------------------------------------------------------- properties
# extra search words (bus systems, uses) found on the page
KEYWORDS = [("knx eib", r"\bknx\b|\beib\b|instabus|e-bus"), ("profibus", r"profibus"), ("profinet", r"profinet"),
            ("ethercat", r"ethercat"), ("devicenet", r"devicenet"), ("canopen can", r"can-?bus|canopen"),
            ("modbus", r"modbus"), ("bacnet", r"bacnet"), ("dali", r"\bdali\b"), ("lon", r"\blon\b|lonworks"),
            ("rs485", r"rs-?485"), ("asi", r"as-?interface|\bas-?i\b"), ("iolink", r"io-?link"), ("hart", r"\bhart\b"),
            ("mbus", r"m-bus"), ("pt100 sensor", r"pt ?100|thermoelement|sensor"), ("solar pv", r"solar|photovolt"),
            ("brandmelde firealarm", r"brandmelde|fire alarm"), ("rwa", r"\brwa\b|rauchabzug"),
            ("frequenzumrichter vfd", r"frequenzumrichter|\bvfd\b|inverter"),
            ("lautsprecher speaker", r"lautsprecher|loudspeaker"), ("aufzug lift elevator", r"aufzug|\blift\b|elevator"),
            ("kran crane", r"\bkran|crane"), ("wind", r"windkraft|wind turbine|\bwtg\b"), ("schiff ship marine", r"schiff|marine|offshore")]

def properties(text, name, lang, chain_catalog):
    t = re.sub(r"[ \t]+", " ", text)
    # drop cross references to sister types ("geschirmte Analogtype: Y-CY-JB, siehe Seite 62")
    t = re.sub(r"[^\n.•Ⴠ]*(analogtype|siehe seite|see page|similar type|alternative)[^\n.•Ⴠ]*", " ", t, flags=re.I)
    tl = t.lower()
    nm = name.lower()
    f = set()
    if has(t, r"abschirmung|schirm\s*:|gesamtschirm|paarschirm|folienschirm|kupfergeflecht|cu-geflecht|"
              r"geflecht aus (verzinnten )?cu|geflechtschirm|kupferdrahtschirm|cu-schirm|schirmgeflecht|"
              r"screen(ed|ing)?\b|tinned.copper braid|copper braid|overall shield|braided shield|\bshield(ed|ing)\b"
              r"|aluminium-kaschierte|alu-kaschiert|al-kaschiert"):
        f.add("shield")
    if re.search(r"(^|[\s\-/])(c|cy|cy-|yc|dy)(\b|-)|-c-|\(st\)|s/ftp|sf/utp|sf/ftp|s/utp|f/utp|u/ftp|\bcy\b|"
                 r"-c\b|-cy\b|emv|ycp|\bslcy|\bsc\b", nm):
        f.add("shield")
    if has(t, r"schutzleiter gn-ge|g\s*=\s*mit schutzleiter|grün-gelb|gn-ge|gn/ye|gn-ye|green-yellow|"
              r"green/yellow|g\s*=\s*with"):
        f.add("pe")
    if has(t, r"feindrähtig|feinstdrähtig|kl\.?\s*[56]\b|class\s*[56]\b|cl\.\s*[56]\b|fine.wire|extra.fine|"
              r"superfine|flexible?\b|flexibel"):
        f.add("flexible")
    if chain_catalog or has(t, r"schleppkett|energieführungskett|drag.chain|power.chain|cable.chain|"
                               r"continuous flexing|chain application|heluchain|schleppkettenfähig"):
        f.add("chain")
        f.add("flexible")
    if has(t, r"torsion"):
        f.add("torsion")
    if has(t, r"halogenfrei|halogen-free|halogen free|\blsz?0h\b|\bls0h\b|\blsoh\b|\bfrnc\b|hffr|zero halogen"):
        f.add("halogenfree")
    if has(t, r"flammwidrig|flame.retardant|flame.retardancy|60332-[13]|\bvw-1\b|\bft[124]\b|selbstverlöschend|"
              r"self.extinguishing"):
        f.add("flame")
    if has(t, r"uv-beständig|uv-beständigkeit|uv beständig|uv.resistan|uv-strahlung|uv stabil|4892-2|"
              r"witterungsbeständig|weather.resistan|weatherproof"):
        f.add("uv")
    if has(t, r"im freien|outdoor|freiluft|witterungsbeständig|weather.resistan|open air"):
        f.add("outdoor")
    if has(t, r"ölbeständig|öl-? und|oil.resistan|oil resistance|ölfest|\böl\b"):
        f.add("oil")
    if has(t, r"erdverleg|in erde\b|im erdreich|direkte erdverlegung|direct.burial|underground|in the ground|"
              r"in soil|buried|zur verlegung in erde"):
        f.add("burial")
    if re.search(r"\bul\b|ul-style|ul style|\bawm\b|culus|ul/csa|\bcsa\b|ul listed|nec\b|\btc-er\b|\bmtw\b", tl) \
            or "ul/csa" in nm or re.search(r"\bul\b", nm):
        f.add("ul")
    if has(t, r"eigensicher|intrinsically safe|\bex[- ]?i\b|explosionsgef|hazardous area|atex"):
        f.add("intrinsic")
    if has(t, r"funktionserhalt|\bfe ?180\b|\be ?30\b|\be ?90\b|\bph ?(30|90|120)\b|circuit integrity|"
              r"fire.resistant cable|iec 60331"):
        f.add("fireproof")
    if has(t, r"reinraum|clean.?room"):
        f.add("cleanroom")
    if has(t, r"lebensmittel|food|\bfda\b|ecolab|hygien"):
        f.add("food")
    if has(t, r"stahldraht|stahlgeflecht|stahlband|armier|armou?r|steel.wire|steel braid|\bswa\b|nagetier|rodent"):
        f.add("armour")
    if has(t, r"paarverseilt|paarig|paarweise|twisted pair|in pairs|pairs twisted|\bpaar\b|\bpairs?\b|"
              r"zu paaren verseilt") or re.search(r"paar|pair|\btp\b", nm):
        f.add("paired")
    if has(t, r"\bad8\b|wasserbeständig|wasserdicht|längswasserdicht|trinkwasser|submersible|water.resistan|"
              r"water-tight|under water|unterwasser|im wasser\b|in water\b|hydrolyse"):
        f.add("water")
    if re.search(r"aluminium-leiter|alu-leiter|alu-litze|aluminiumleiter|aluminium conductor|al-leiter|"
                 r"\balu\b|aluminium-?kabel", tl) and re.search(r"\b(n?a\w*y|alu|n?a2x)", nm + " " + tl[:200]):
        if re.search(r"alu|^na|^\(n\)a", nm) or "aluminium-leiter" in tl or "alu-litze" in tl:
            f.add("alu")

    # radiation resistance in Mrad (1 Mrad = 10^6 cJ/kg = 10 kGy)
    rad = 0.0
    for m in re.finditer(r"(\d+(?:[.,]\d+)?)\s*(?:x|×)\s*10\s*(?:\^?\s*)?6\s*cj\s*/\s*kg", tl):
        rad = max(rad, num(m.group(1)))
    for m in re.finditer(r"(\d+(?:[.,]\d+)?)\s*mrad", tl):
        rad = max(rad, num(m.group(1)))
    for m in re.finditer(r"(?:strahl|radiation)[^.\n]{0,60}?(\d+(?:[.,]\d+)?)\s*(k?gy)\b", tl):
        v = num(m.group(1)) / (10.0 if m.group(2) == "kgy" else 10000.0)
        rad = max(rad, v)
    if rad > 0:
        f.add("radiation")

    # temperatures
    lows, highs, moved_lows = [], [], []
    for m in re.finditer(r"([-–+]?\s?\d{1,3})\s*°?\s*c?\s*(?:bis|to|\.\.\.|…|-|–)\s*\+?\s?(\d{2,3})\s*°\s*c", tl):
        lo = int(m.group(1).replace("–", "-").replace(" ", "").replace("+", ""))
        hi = int(m.group(2))
        if -80 <= lo < hi <= 400 and hi - lo >= 20:
            lows.append(lo)
            highs.append(hi)
            ctxb = tl[max(0, m.start() - 40):m.start()]
            if re.search(r"bewegt(?!\s*-)|flexing|moving|flexibel|flexible|mobile", ctxb) and "nicht bewegt" not in ctxb:
                moved_lows.append(lo)
    for m in re.finditer(r"temperaturbereich[^\n]{0,30}?(-\d{1,2}) bis \+(\d{2,3})", tl):
        lows.append(int(m.group(1)))
        highs.append(int(m.group(2)))
    m1 = re.search(r"temperaturbereich betrieb min\.?:?\s*([-–+]?\d{1,3})", tl)
    m2 = re.search(r"temperaturbereich betrieb max\.?:?\s*\+?(\d{1,3})", tl)
    if m1 and m2:
        lows.append(int(m1.group(1).replace("–", "-").replace("+", "")))
        highs.append(int(m2.group(1)))
    tmin = min(lows) if lows else None
    tmax = max(highs) if highs else None
    if tmin is not None and tmin <= -40:
        f.add("cold")
    if tmax is not None and tmax >= 105:
        f.add("heat")

    # voltage (line-line) in V
    umax = 0
    volt = ""
    for m in re.finditer(r"(\d{2,3}(?:,\d)?)\s*/\s*(\d{2,4})\s*(k?v)\b", tl):
        a, b, unit = num(m.group(1)), num(m.group(2)), m.group(3)
        if a not in (100, 150, 225, 250, 300, 350, 450, 600, 900, 6, 8.7, 12, 18, 19, 26):
            continue
        v = b * (1000 if unit == "kv" else 1)
        if unit == "v" and b < 20:
            continue
        if v > umax and v <= 50000:
            umax, volt = v, m.group(0).replace("kv", "kV").replace("v", "V")
    for m in re.finditer(r"(\d,\d|\d\.\d)\s*/\s*(\d(?:,\d)?)\s*kv", tl):
        v = num(m.group(2)) * 1000
        if v > umax:
            umax, volt = v, m.group(0).replace("kv", "kV")
    if umax == 0:
        for m in re.finditer(r"(?:nennspannung|nominal voltage|rated voltage|ul|awm|max\.? operating)[^\n]{0,40}?"
                             r"(\d{2,4})\s*v\b", tl):
            v = int(m.group(1))
            if v > umax:
                umax, volt = v, f"{v} V"

    keys = sorted({k for k, pat in KEYWORDS if re.search(pat, tl)})
    cpr = ""
    m = re.search(r"\b(B2ca|Cca|Dca|Eca|Fca|Aca|B1ca)\b", t)
    if m:
        cpr = m.group(1)

    sheath = ""
    mats = [("PUR", r"\bpur\b|polyurethan|polyurethane|\btmpu\b|11y\b"), ("PVC", r"\bpvc\b"),
            ("FRNC/LSOH", r"frnc|lsoh|ls0h|halogenfreie[rn]? (compound|mischung|polymer)|hffr|halogen-free compound|\bhm\d"),
            ("TPE", r"\btpe(-[oeu])?\b|thermoplastisches elastomer|thermoplastic elastomer"),
            ("Gummi", r"gummi|rubber|\bem\d|\bep[dr]m?\b|polychloropren|\bpcp\b|neopren|\bcpe\b|\bcsm\b"),
            ("Silikon", r"silikon|silicone"), ("PTFE/FEP", r"ptfe|\bfep\b|\bpfa\b|\betfe\b|fluor"),
            ("PE", r"\bpe\b|polyethylen|polyethylene|\b2y\b"), ("PP", r"\bpp\b|polypropylen")]
    for mm in re.finditer(r"außenmantel|outer sheath|außenmantel aus|mantel aus|mantel:|sheath:?|jacket", tl):
        window = tl[mm.end():mm.end() + 90]
        best = None
        for mat, pat in mats:
            m2 = re.search(pat, window)
            if m2 and (best is None or m2.start() < best[0]):
                best = (m2.start(), mat)
        if best:
            sheath = best[1]
            break
    if not sheath:
        for mat, pat in mats:
            if re.search(pat, nm):
                sheath = mat
                break
    return f, rad, tmin, (min(moved_lows) if moved_lows else None), tmax, int(umax), volt, cpr, sheath, keys


# ---------------------------------------------------------------- page parsing
def product_title(lines, tech_idx, src):
    """(title, subtitle) of a product page."""
    if src == "lapp":
        segs = []
        for ln in lines[:tech_idx]:
            for s in segments(ln):
                if s in SIDEBAR or s.startswith("•") or len(s) < 3 or re.fullmatch(r"[A-Z]{1,4}", s):
                    continue
                segs.append(s)
        # skip the two header lines (product group, sub group)
        body = segs[2:] if len(segs) > 2 else segs
        title = body[0] if body else ""
        sub = body[1] if len(body) > 1 else ""
        return title, sub, " / ".join(segs[:2])
    # HELU: chapter = first text line if it is a known chapter heading; title = text block above "Technische Daten"
    chapter = ""
    for ln in lines[:4]:
        if ln.strip():
            first = segments(ln)[0]
            if first in CHAPTERS.get(src, set()):
                chapter = first
            break
    title, sub = "", ""
    if src == "helu-chain":
        cand = [segments(ln) for ln in lines[:tech_idx] if ln.strip()]
        cand = [c[0] for c in cand if c and len(c[0]) > 2 and not c[0].startswith(("•", "-"))]
        if cand and re.fullmatch(r"(BUS-Leitungen|Industrial Ethernet|Datenleitungen|Busleitungen|Steuerleitungen|"
                                 r"Motorleitungen|Aderleitungen|Servo-/Hybridleitungen|Geberleitungen|Lichtwellenleiter)",
                                 cand[0]):
            chapter = cand.pop(0)
        title = cand[0] if cand else ""
        sub = cand[1] if len(cand) > 1 and cand[1].upper() != "TECHNISCHE DATEN" else ""
        return title, sub, chapter
    block = []
    seen_chapter = False
    for ln in lines[:tech_idx]:
        s = segments(ln)
        if not s:
            continue
        if not seen_chapter and s[0] == chapter:
            seen_chapter = True
            continue
        if len(s[0]) <= 2:
            continue
        block.append(s[0])
    title = " ".join(block[:3])
    return title, title, chapter


CHAIN_CHAPTERS = [(24, "Datenleitungen"), (44, "Busleitungen"), (70, "Steuerleitungen"), (100, "Motorleitungen"),
                  (110, "Aderleitungen"), (120, "Servo-/Hybridleitungen"), (132, "Geberleitungen"),
                  (136, "Lichtwellenleiter"), (140, "")]


def chain_chapter(page):
    ch = ""
    for p, name in CHAIN_CHAPTERS:
        if page >= p:
            ch = name
    return ch


NOT_CABLE = re.compile(r"^(SILVYN|SKINTOP|SKINDICHT|EPIC|FLEXIMARK|SKINDICH|Article|Connector|Kabelverschraubung|"
                       r"HELUTOP|HELU-S|Schrumpf|Aderendh|Kabelschuh|Werkzeug|KM-|Typ S|STK|SPSP|Einsatzkriterien)", re.I)

NOT_CABLE_CHAPTER = re.compile(r"Kabelverschraub|Konfektioniert|Aderendhülsen|Werkzeug|Schrumpf|Kabelschutz|Tools and|"
                               r"Cable glands|Marking|Protection and guiding|Connectors|connector|Kontermutter|"
                               r"Artikelnummern|Typenverzeichnis|AUSWAHLTABELLE|FACHBEGRIFFE", re.I)

ART = re.compile(r"(?<![\d.,/\w-])(\d{5,8}x?)(?![\d.,/]|\s*mm)")
SPEC_X = re.compile(
    r"(?<![\d.,])(\d{1,3})(?:\.0)?\s*[xX×]\s*([124])\s*[xX×]\s*"
    r"(AWG\s*\d{2}(?:/\d+)?|\d{2}\s*/\s*\d+\s*AWG|\d{1,3}(?:[,.]\d{1,3})?)(\s*mm(?!²))?"
    r"|(?<![\d.,])(\d{1,3})(?:\.0)?\s*([xXGg×])\s*(AWG\s*\d{1,2}(?:/\d+)?|\d{2}\s*/\s*\d+\s*AWG|\d{1,3}(?:[,.]\d{1,3})?)"
    r"(?:\s*\+\s*(\d{1,2})\s*([xXGg×])\s*(\d{1,3}(?:[,.]\d{1,3})?))?")


def awg_cs(tok):
    m = re.search(r"(\d{1,2})", tok.replace("AWG", " ").split("/")[0]) if tok.upper().startswith("AWG") else \
        re.match(r"(\d{2})", tok)
    return AWG_MM2.get(int(m.group(1)), 0.2) if m else None


def spec_from(m):
    def cs_of(tok, dia=False):
        if "AWG" in tok.upper():
            return awg_cs(tok.strip())
        v = num(tok)
        # conductor diameter (e.g. "1x2x0,64 mm", "2x2x0,8 mm") is kept as printed, like J-Y(St)Y 2x2x0,8
        return v

    def fmt(v):
        return ("%g" % v).replace(".", ",")

    if m.group(1):
        n, k, c = int(m.group(1)), int(m.group(2)), cs_of(m.group(3), bool(m.group(4)))
        if c is None:
            return None
        return f"{n}x{k}x{fmt(c)}" if k > 1 else f"{n}x{fmt(c)}"
    n, sep, c = int(m.group(5)), m.group(6), cs_of(m.group(7))
    if c is None or n == 0 or c <= 0 or c > 1000:
        return None
    sp = f"{n}{'G' if sep in 'Gg' else 'x'}{fmt(c)}"
    if m.group(8):
        sp += f"+{int(m.group(8))}{'G' if m.group(9) in 'Gg' else 'x'}{fmt(num(m.group(10)))}"
    return sp


def page_rows(lines, single):
    rows = []
    for i, ln in enumerate(lines):
        arts = list(ART.finditer(ln))
        used = False
        for j, a in enumerate(arts):
            seg_end = arts[j + 1].start() if j + 1 < len(arts) else len(ln)
            seg = ln[a.end():min(seg_end, a.end() + 110)]
            m = SPEC_X.search(seg)
            if m and not re.match(r"\s*mm", seg[m.end():]):
                sp = spec_from(m)
                if sp:
                    rows.append((a.group(1), sp))
                    used = True
                    continue
            if single:
                m2 = re.match(r"\s+(?:[A-Za-z/<>-]+\s+)?(\d{1,3}(?:[,.]\d{1,2})?)\s{2,}", seg)
                if m2 and num(m2.group(1)) > 0:
                    rows.append((a.group(1), "1x" + m2.group(1).replace(".", ",")))
                    used = True
        if not used:
            m = ROW2.match(ln)
            if m:
                rows.append((m.group(2), norm_spec(m.group(1))))
        # data sheets: "Artikelnummer   80053, U/UTP 4x2xAWG24/1 PVC    81448, …"
        if re.match(r"\s*Artikelnummer\b", ln):
            found = re.findall(r"(\d{5,8}),\s*([^,]*?)(?=\s{3,}|$)", ln)
            aufbau = next((l for l in lines if re.match(r"\s*Aufbau\s{2,}\S", l)), "")
            aufbau_specs = [spec_from(m) for m in SPEC_X.finditer(aufbau)]
            for k, (art, desc) in enumerate(found):
                m = SPEC_X.search(desc)
                sp = spec_from(m) if m else None
                sp = sp or (aufbau_specs[k] if k < len(aufbau_specs) else (aufbau_specs[0] if aufbau_specs else None))
                if sp:
                    rows.append((art, sp))
        # single cores: "Artikel-Nr. 26405 26406 …" followed by "0,14  1,1 …" (one number per colour)
        m = re.match(r"\s*(?:Artikel-Nr\.?|Art\.-Nr\.?|Article number)\s+(\d{5,8})\b", ln)
        if m and i + 1 < len(lines):
            m2 = re.match(r"\s*(\d{1,3}(?:[,.]\d{1,2})?)\s{2,}", lines[i + 1])
            if m2:
                rows.append((m.group(1), "1x" + m2.group(1).replace(".", ",")))
    return rows


CHAPTERS = {}


def parse_source(key, path):
    maker, label, lang = SOURCES[key]
    with open(path, encoding="utf-8", errors="replace") as fh:
        pages = fh.read().split("\f")
    # chapter headings = first lines that repeat on several pages
    counts = {}
    for page in pages:
        for ln in page.split("\n")[:4]:
            if ln.strip():
                first = segments(ln)[0]
                counts[first] = counts.get(first, 0) + 1
                break
    CHAPTERS[key] = {k for k, n in counts.items() if n >= 2 and ("," not in k or " / " in k or n >= 4)}
    prev_chapter = ""
    tech_re = re.compile(r"Technische Daten|TECHNISCHE DATEN" if lang == "de" else r"Technical data")
    products = []
    current = None
    last_page = -10
    for idx, page in enumerate(pages):
        pno = idx + 1
        lines = page.split("\n")
        tech = [i for i, ln in enumerate(lines) if tech_re.search(ln)]
        if tech:
            title, sub, chapter = product_title(lines, tech[0], key)
            if key == "helu-chain":
                chapter = chain_chapter(pno)
            if lang == "de":
                chapter = chapter or prev_chapter
                prev_chapter = chapter
            name = name_from_title(title) if lang == "de" else re.split(r"\s{3,}", title)[0].strip()
            if (not title or re.search(r"[\x00-\x1f]", name) or NOT_CABLE.search(name)
                    or not re.search(r"[A-Za-zÄÖÜ]{2}", name)) or NOT_CABLE_CHAPTER.search(chapter):
                current = None
                continue
            flags, rad, tmin, tmin_moved, tmax, umax, volt, cpr, sheath, keys = properties(page, name, lang, key == "helu-chain")
            cat = category(" ".join([name, sub if lang == "en" else title]))
            if cat == "other":
                cat = category(chapter)
            if key == "helu-alu" and cat in ("other", "control"):
                cat = "power"
            current = OrderedDict(name=name, maker=maker, sub=(sub if lang == "en" else title), chapter=chapter,
                                  source=label, page=pno, cat=cat, flags=flags, rad=rad, tmin=tmin,
                                  tmin_moved=tmin_moved, tmax=tmax, umax=umax, volt=volt, cpr=cpr, sheath=sheath,
                                  keys=keys, variants=OrderedDict())
            products.append(current)
            last_page = pno
        elif current is None or pno - last_page > 3:
            continue
        rows = page_rows(lines, current["cat"] == "single")
        if rows and not tech:
            last_page = pno  # continuation of the article table
        for art, spec in rows:
            if parse_spec(spec):
                current["variants"].setdefault(art, spec)
    return [p for p in products if p["variants"]]


def finish(p):
    specs = [parse_spec(s) for s in p["variants"].values()]
    specs = [s for s in specs if s]
    if p["cat"] == "other":
        ctx = (p["chapter"] + " " + p["name"]).lower()
        if re.search(r"medientechnik|sound|audio|lautsprecher", ctx):
            p["cat"] = "data"
        elif re.search(r"tauch|wasser", ctx):
            p["cat"] = "power"
        else:
            p["cat"] = "single" if specs and all(s[0] == 1 for s in specs) else "control"
    if any(s[2] for s in specs):
        p["flags"].add("pe")
    if any(s[3] for s in specs):
        p["flags"].add("paired")
    cs = [s[1] for s in specs]
    # categories by cross-section: a "control" cable with big sections is also a power cable
    return p


def merge(products):
    out = OrderedDict()
    for p in products:
        key = (p["maker"], re.sub(r"[\s®™]", "", p["name"].lower()))
        if key in out and out[key]["source"] == p["source"]:
            key = key + (p["page"],)  # same name twice in one catalog: keep both
        if key in out:
            q = out[key]
            q["flags"] |= p["flags"]
            for a, s in p["variants"].items():
                q["variants"].setdefault(a, s)
            q["rad"] = max(q["rad"], p["rad"])
            for k in ("tmin", "tmax", "volt", "cpr", "sheath", "tmin_moved"):
                if not q[k] and p[k]:
                    q[k] = p[k]
            q["umax"] = max(q["umax"], p["umax"])
            q["keys"] = sorted(set(q["keys"]) | set(p["keys"]))
            if p["source"] not in q["source"]:
                q["also"] = q.get("also", []) + [f'{p["source"]} S. {p["page"]}']
        else:
            out[key] = p
    return list(out.values())


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def emit(products, path):
    lines = [
        "// GENERATED by tools/cabledb/parse_catalogs.py – do not edit by hand.",
        "// Cable products from the HELU and LAPP catalogs (name, properties, article numbers per",
        "// \"cores x cross-section\"). Properties were found by keywords in the catalog pages: always check the datasheet.",
        '#include "elc/cabledb.hpp"',
        "",
        "namespace elc::cabledb {",
        "",
        "const std::vector<Product>& products() {",
        "    static const std::vector<Product> list = {",
    ]
    for p in products:
        variants = ";".join(f"{a}:{s}" for a, s in p["variants"].items())
        note = "; ".join(p.get("also", []))
        lines.append(
            "        {%s, %s, %s, %s, %s, %d, Cat::%s, 0x%Xu, %s, %s, %s, %d, %s, %s, %s, %s, %s, %s, %s}," % (
                cstr(p["maker"]), cstr(p["name"]), cstr(p["sub"]), cstr(p["chapter"]), cstr(p["source"]),
                p["page"], p["cat"], sum(BIT[f] for f in p["flags"]),
                ("%g" % p["rad"]) if p["rad"] else "0",
                str(p["tmin"]) if p["tmin"] is not None else "kNoTemp",
                str(p["tmin_moved"]) if p["tmin_moved"] is not None else "kNoTemp",
                p["umax"], (str(p["tmax"]) if p["tmax"] is not None else "kNoTemp"),
                cstr(p["volt"]), cstr(p["cpr"]), cstr(p["sheath"]), cstr(variants), cstr(note), cstr(" ".join(p["keys"]))))
    lines += ["    };", "    return list;", "}", "", "}  // namespace elc::cabledb", ""]
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--json")
    ap.add_argument("sources", nargs="+", help="key=path.txt")
    args = ap.parse_args()
    allp = []
    for s in args.sources:
        key, path = s.split("=", 1)
        ps = parse_source(key, path)
        print(f"{key}: {len(ps)} products, {sum(len(p['variants']) for p in ps)} variants", file=sys.stderr)
        allp += ps
    allp = merge([finish(p) for p in allp])
    allp.sort(key=lambda p: (p["maker"], p["name"].lower()))
    print(f"total after merge: {len(allp)} products", file=sys.stderr)
    emit(allp, args.out)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as fh:
            json.dump([dict(p, flags=sorted(p["flags"])) for p in allp], fh, ensure_ascii=False, indent=1)


if __name__ == "__main__":
    main()
