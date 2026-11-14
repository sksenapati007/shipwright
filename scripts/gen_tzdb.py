#!/usr/bin/env python3
"""Generate firmware/src/sys/tzdb_data.cpp: a compact city -> POSIX TZ rule table (Settings > Time > Time zone).

Source: the IANA tz database (public domain), through the PyPI `tzdata` package pinned in requirements-dev.txt. Each
zone's compiled TZif file ends with a POSIX TZ footer string (e.g. "GMT0BST,M3.5.0/1,M10.5.0"); that string is what the
firmware stores, so daylight saving follows the rule with no network. Cities, not every zone: each city names one IANA
zone, and zones that share a rule string share one table entry.

Usage: python3 scripts/gen_tzdb.py            write the file
       python3 scripts/gen_tzdb.py --check    exit 1 if the file on disk differs from what would be generated
"""
import importlib.metadata
import importlib.resources
import os
import sys

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "firmware", "src", "sys", "tzdb_data.cpp")
MAX_POSIX = 47  # timeutil::kPosixCap - 1
MAX_NAME = 31   # timeutil::kCityCap - 1

# zone -> "City,CC; City,CC; ..."
ZONES = {
    # Europe
    "Europe/London": "London,GB; Edinburgh,GB; Cardiff,GB; Belfast,GB; Manchester,GB; Glasgow,GB; Birmingham,GB; Liverpool,GB",
    "Europe/Dublin": "Dublin,IE; Cork,IE",
    "Europe/Lisbon": "Lisbon,PT; Porto,PT",
    "Atlantic/Azores": "Azores,PT",
    "Atlantic/Madeira": "Funchal,PT",
    "Atlantic/Canary": "Las Palmas,ES",
    "Europe/Madrid": "Madrid,ES; Barcelona,ES; Valencia,ES; Seville,ES; Bilbao,ES",
    "Europe/Paris": "Paris,FR; Lyon,FR; Marseille,FR; Toulouse,FR; Nice,FR",
    "Europe/Brussels": "Brussels,BE; Antwerp,BE",
    "Europe/Amsterdam": "Amsterdam,NL; Rotterdam,NL; The Hague,NL",
    "Europe/Luxembourg": "Luxembourg,LU",
    "Europe/Berlin": "Berlin,DE; Hamburg,DE; Munich,DE; Frankfurt,DE; Cologne,DE; Stuttgart,DE",
    "Europe/Zurich": "Zurich,CH; Geneva,CH; Bern,CH",
    "Europe/Vienna": "Vienna,AT; Salzburg,AT",
    "Europe/Rome": "Rome,IT; Milan,IT; Naples,IT; Turin,IT; Florence,IT",
    "Europe/Prague": "Prague,CZ",
    "Europe/Bratislava": "Bratislava,SK",
    "Europe/Warsaw": "Warsaw,PL; Krakow,PL; Gdansk,PL",
    "Europe/Budapest": "Budapest,HU",
    "Europe/Ljubljana": "Ljubljana,SI",
    "Europe/Zagreb": "Zagreb,HR",
    "Europe/Belgrade": "Belgrade,RS",
    "Europe/Sarajevo": "Sarajevo,BA",
    "Europe/Skopje": "Skopje,MK",
    "Europe/Tirane": "Tirana,AL",
    "Europe/Malta": "Valletta,MT",
    "Europe/Copenhagen": "Copenhagen,DK",
    "Europe/Stockholm": "Stockholm,SE; Gothenburg,SE",
    "Europe/Oslo": "Oslo,NO; Bergen,NO",
    "Europe/Helsinki": "Helsinki,FI",
    "Europe/Tallinn": "Tallinn,EE",
    "Europe/Riga": "Riga,LV",
    "Europe/Vilnius": "Vilnius,LT",
    "Europe/Athens": "Athens,GR",
    "Europe/Bucharest": "Bucharest,RO",
    "Europe/Sofia": "Sofia,BG",
    "Europe/Chisinau": "Chisinau,MD",
    "Europe/Kyiv": "Kyiv,UA",
    "Europe/Minsk": "Minsk,BY",
    "Europe/Moscow": "Moscow,RU; Saint Petersburg,RU",
    "Europe/Istanbul": "Istanbul,TR; Ankara,TR; Izmir,TR",
    "Atlantic/Reykjavik": "Reykjavik,IS",
    # Africa
    "Africa/Casablanca": "Casablanca,MA",
    "Africa/Algiers": "Algiers,DZ",
    "Africa/Tunis": "Tunis,TN",
    "Africa/Tripoli": "Tripoli,LY",
    "Africa/Cairo": "Cairo,EG; Alexandria,EG",
    "Africa/Khartoum": "Khartoum,SD",
    "Africa/Lagos": "Lagos,NG; Abuja,NG; Kinshasa,CD; Luanda,AO",
    "Africa/Accra": "Accra,GH",
    "Africa/Abidjan": "Abidjan,CI; Dakar,SN",
    "Africa/Addis_Ababa": "Addis Ababa,ET",
    "Africa/Nairobi": "Nairobi,KE; Kampala,UG; Dar es Salaam,TZ; Mogadishu,SO",
    "Africa/Johannesburg": "Johannesburg,ZA; Cape Town,ZA; Durban,ZA; Pretoria,ZA",
    "Africa/Maputo": "Maputo,MZ; Harare,ZW; Lusaka,ZM",
    "Africa/Windhoek": "Windhoek,NA",
    "Indian/Mauritius": "Port Louis,MU",
    "Indian/Antananarivo": "Antananarivo,MG",
    # Middle East and Asia
    "Asia/Jerusalem": "Jerusalem,IL; Tel Aviv,IL",
    "Asia/Beirut": "Beirut,LB",
    "Asia/Amman": "Amman,JO",
    "Asia/Damascus": "Damascus,SY",
    "Asia/Baghdad": "Baghdad,IQ",
    "Asia/Riyadh": "Riyadh,SA; Jeddah,SA; Mecca,SA; Kuwait City,KW",
    "Asia/Qatar": "Doha,QA",
    "Asia/Dubai": "Dubai,AE; Abu Dhabi,AE; Muscat,OM",
    "Asia/Tehran": "Tehran,IR",
    "Asia/Kabul": "Kabul,AF",
    "Asia/Karachi": "Karachi,PK; Lahore,PK; Islamabad,PK",
    "Asia/Tashkent": "Tashkent,UZ",
    "Asia/Almaty": "Almaty,KZ",
    "Asia/Baku": "Baku,AZ",
    "Asia/Tbilisi": "Tbilisi,GE",
    "Asia/Yerevan": "Yerevan,AM",
    "Asia/Kolkata": "Mumbai,IN; Delhi,IN; New Delhi,IN; Bengaluru,IN; Chennai,IN; Kolkata,IN; Hyderabad,IN; Pune,IN; Ahmedabad,IN",
    "Asia/Colombo": "Colombo,LK",
    "Asia/Kathmandu": "Kathmandu,NP",
    "Asia/Dhaka": "Dhaka,BD",
    "Asia/Yangon": "Yangon,MM",
    "Asia/Bangkok": "Bangkok,TH; Phnom Penh,KH; Vientiane,LA",
    "Asia/Ho_Chi_Minh": "Ho Chi Minh City,VN; Hanoi,VN",
    "Asia/Jakarta": "Jakarta,ID; Surabaya,ID",
    "Asia/Makassar": "Makassar,ID",
    "Asia/Jayapura": "Jayapura,ID",
    "Asia/Singapore": "Singapore,SG",
    "Asia/Kuala_Lumpur": "Kuala Lumpur,MY",
    "Asia/Manila": "Manila,PH",
    "Asia/Hong_Kong": "Hong Kong,HK",
    "Asia/Shanghai": "Shanghai,CN; Beijing,CN; Shenzhen,CN; Guangzhou,CN; Chengdu,CN",
    "Asia/Taipei": "Taipei,TW",
    "Asia/Seoul": "Seoul,KR; Busan,KR",
    "Asia/Tokyo": "Tokyo,JP; Osaka,JP; Kyoto,JP; Sapporo,JP; Yokohama,JP",
    "Asia/Ulaanbaatar": "Ulaanbaatar,MN",
    "Asia/Yekaterinburg": "Yekaterinburg,RU",
    "Asia/Novosibirsk": "Novosibirsk,RU",
    "Asia/Krasnoyarsk": "Krasnoyarsk,RU",
    "Asia/Irkutsk": "Irkutsk,RU",
    "Asia/Yakutsk": "Yakutsk,RU",
    "Asia/Vladivostok": "Vladivostok,RU",
    "Asia/Kamchatka": "Kamchatka,RU",
    # Oceania
    "Australia/Sydney": "Sydney,AU; Canberra,AU",
    "Australia/Melbourne": "Melbourne,AU",
    "Australia/Brisbane": "Brisbane,AU",
    "Australia/Adelaide": "Adelaide,AU",
    "Australia/Darwin": "Darwin,AU",
    "Australia/Perth": "Perth,AU",
    "Australia/Hobart": "Hobart,AU",
    "Australia/Lord_Howe": "Lord Howe Island,AU",
    "Pacific/Auckland": "Auckland,NZ; Wellington,NZ; Christchurch,NZ",
    "Pacific/Chatham": "Chatham Islands,NZ",
    "Pacific/Fiji": "Suva,FJ",
    "Pacific/Port_Moresby": "Port Moresby,PG",
    "Pacific/Noumea": "Noumea,NC",
    "Pacific/Guam": "Guam,GU",
    "Pacific/Tongatapu": "Nukualofa,TO",
    "Pacific/Apia": "Apia,WS",
    "Pacific/Tahiti": "Papeete,PF",
    "Pacific/Honolulu": "Honolulu,US",
    # North America
    "America/New_York": "New York,US; Boston,US; Washington DC,US; Philadelphia,US; Atlanta,US; Miami,US; Orlando,US; Charlotte,US; Pittsburgh,US",
    "America/Detroit": "Detroit,US",
    "America/Toronto": "Toronto,CA; Montreal,CA; Ottawa,CA",
    "America/Chicago": "Chicago,US; Houston,US; Dallas,US; Austin,US; San Antonio,US; New Orleans,US; Minneapolis,US; Nashville,US; Kansas City,US; Milwaukee,US",
    "America/Winnipeg": "Winnipeg,CA",
    "America/Regina": "Regina,CA; Saskatoon,CA",
    "America/Denver": "Denver,US; Salt Lake City,US; Albuquerque,US; Boise,US",
    "America/Edmonton": "Edmonton,CA; Calgary,CA",
    "America/Phoenix": "Phoenix,US",
    "America/Los_Angeles": "Los Angeles,US; San Francisco,US; San Diego,US; Seattle,US; Portland,US; Las Vegas,US; San Jose,US; Sacramento,US",
    "America/Vancouver": "Vancouver,CA",
    "America/Anchorage": "Anchorage,US",
    "America/Halifax": "Halifax,CA",
    "America/St_Johns": "St. John's,CA",
    "America/Mexico_City": "Mexico City,MX; Guadalajara,MX; Monterrey,MX",
    "America/Tijuana": "Tijuana,MX",
    "America/Cancun": "Cancun,MX",
    "America/Guatemala": "Guatemala City,GT; San Salvador,SV; Tegucigalpa,HN",
    "America/Costa_Rica": "San Jose,CR",
    "America/Panama": "Panama City,PA",
    "America/Havana": "Havana,CU",
    "America/Jamaica": "Kingston,JM",
    "America/Port-au-Prince": "Port-au-Prince,HT",
    "America/Santo_Domingo": "Santo Domingo,DO",
    "America/Puerto_Rico": "San Juan,PR",
    "America/Nuuk": "Nuuk,GL",
    # South America
    "America/Bogota": "Bogota,CO; Medellin,CO",
    "America/Lima": "Lima,PE",
    "America/Guayaquil": "Quito,EC; Guayaquil,EC",
    "America/Caracas": "Caracas,VE",
    "America/La_Paz": "La Paz,BO",
    "America/Santiago": "Santiago,CL",
    "America/Argentina/Buenos_Aires": "Buenos Aires,AR; Cordoba,AR",
    "America/Montevideo": "Montevideo,UY",
    "America/Asuncion": "Asuncion,PY",
    "America/Sao_Paulo": "Sao Paulo,BR; Rio de Janeiro,BR; Brasilia,BR; Belo Horizonte,BR",
    "America/Manaus": "Manaus,BR",
    "America/Fortaleza": "Fortaleza,BR; Recife,BR; Salvador,BR",
}


def footer(zone):
    pkg = importlib.resources.files("tzdata.zoneinfo")
    data = pkg.joinpath(*zone.split("/")).read_bytes()
    assert data[:4] == b"TZif", zone
    tail = data.rstrip(b"\n").rsplit(b"\n", 1)[1].decode("ascii")
    assert tail and len(tail) <= MAX_POSIX, (zone, tail)
    return tail


def generate():
    ver = importlib.metadata.version("tzdata")
    cities = []  # (name, posix)
    for zone, names in ZONES.items():
        posix = footer(zone)
        for n in names.split(";"):
            name, cc = [s.strip() for s in n.split(",")]
            disp = "%s, %s" % (name, cc)
            assert len(disp) <= MAX_NAME, disp
            cities.append((disp, posix))
    cities.sort(key=lambda c: c[0].lower())
    names = [c[0] for c in cities]
    assert len(set(names)) == len(names), "duplicate city name"
    rules = sorted(set(c[1] for c in cities))
    assert len(rules) < 65536
    lines = [
        "// GENERATED by scripts/gen_tzdb.py from the IANA tz database (tzdata %s, public domain). Do not edit." % ver,
        "// %d cities, %d distinct POSIX TZ rules." % (len(cities), len(rules)),
        '#include "sys/tzdb.h"',
        "",
        "namespace tzdb {",
        "",
        "const char* const kRules[] = {",
    ]
    for r in rules:
        lines.append('    "%s",' % r)
    lines += ["};", "const unsigned kRuleCount = %d;" % len(rules), "", "const City kCities[] = {"]
    for n, p in cities:
        lines.append('    {"%s", %d},' % (n, rules.index(p)))
    lines += ["};", "const unsigned kCityCount = %d;" % len(cities), "", "const char kSource[] = \"IANA tz database, tzdata %s\";" % ver, "", "}  // namespace tzdb", ""]
    return "\n".join(lines)


def main():
    text = generate()
    if "--check" in sys.argv:
        cur = open(OUT).read() if os.path.exists(OUT) else ""
        if cur != text:
            print("tzdb_data.cpp is stale: run scripts/gen_tzdb.py")
            return 1
        return 0
    with open(OUT, "w") as f:
        f.write(text)
    print("wrote", os.path.normpath(OUT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
