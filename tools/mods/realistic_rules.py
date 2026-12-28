#!/usr/bin/env python3
# tools/mods/realistic_rules.py OUT_CPP: writes the Realistic City row's rules (native/src/app/RealisticRules.cpp), the
# number of jobs of each building a player places. Only the three job counts of the building's pairs (property
# 0x27812841: jobs $, $$, $$$) are set; a building not listed here keeps the game's.
#
# Sources:
#   HCA     Homes & Communities Agency, Employment Density Guide, 3rd ed. 2015 (m2 of floor per full-time job)
#   NCES    nces.ed.gov Condition of Education, "Staff": 7.4 pupils per staff member, 2019
#   NCES-C  Digest of Education Statistics 2023, table 314.50: students per staff, 4.4 (4-year) and 7.6 (2-year), 2022
#   BEDS    BMC Health Services Research 14:230, table 1: 5.5 full-time staff per bed (2007); floor per bed about 2,000
#           sq ft, 186 m2 (bdcnetwork.com "Oversized healthcare": 1,300-1,600 once, 2,200-2,800 today)
#   BJS     Census of Jails 2019 and 2023: 4 inmates per officer, officers 164,800 of 211,800 staff; prisons 2019:
#           5 prisoners per security staff
#   IMLS    Public Libraries Survey FY2019: 11.4 full-time staff per 25,000 people
#   RELIEF  one post manned all year takes 8,760 / 2,008 = 4.36 people (a fire service's leave figures: Technical Fire
#           Co.); NFPA 1710: 4 on duty per engine; FBI UCR 2018: 30% of police employees are civilians
#   EPA     EPA, Methodology for Power Sector-Specific Employment Analysis (2023), table 8 (staff per MW and per GWh)
#           and appendix II (nuclear: 328 + 0.3235 per MW on site)
#   estimate  no source found: a judgement, to be checked in play
#
# Floor area is the building's own box (property 0x27812810: width, height, depth in metres) times the floors named in
# the row. A box overstates real floor space, so an office's usable area is taken as 0.8 of it (HCA counts net area).
import sys

CAP = 7000   # no building offers more than the largest zoned office, so its street can cope

# the shares of jobs $ / $$ / $$$, from the zoned buildings' own mixes (the demand exemplars' 0x47bb3f30)
OFFICE = (40, 50, 10)    # offices $$
PRIME = (20, 65, 15)     # offices $$$
SHOP = (68, 27, 5)       # shops $$
PLANT = (55, 40, 5)      # manufacturing is 50/45/5; the game drops a $$ count within a tenth of the $ count
TECH = (10, 78, 12)      # high tech, as the High-Tech Industry $$$ Jobs Fix sets it

CV, RW, UT, LM = 0x07bddf1c, 0x8a3858d8, 0xc8dbccba, 0xca386e22
RELIEF = 8760 / 2008


def whole(x):
    return int(x + 0.5)


def offices(w, d, floors, per=12):
    return w * d * floors * 0.8 / per


def hall(w, d, floors, per=95):   # visitor and cultural places: HCA 30-300 m2 per job, 95 is the geometric middle
    return w * d * floors / per


def power(mw, per_mw):
    return mw * per_mw


# A real plant's size: the game's nuclear plant (16,000 a month) taken as an average large nuclear plant, 1,600 MW; the
# other plants by the same tenth of their output. Staff per MW: FOM staff per GW-year / 1000 plus staff per GWh times
# the GWh a MW made in 2019 (coal 4.25, combined cycle 4.82, gas turbine 0.76).
COAL, GAS, PEAK, SOLAR, WIND = 0.235 + 0.027 * 4.25, 0.133 + 0.010 * 4.82, 0.109 + 0.051 * 0.757, 0.286, 0.213

# (group, instance, name, jobs, shares, where the number comes from)
ROWS = [
    # schools, colleges, libraries, museums
    (CV, 0x03140000, 'K-8 school', 500 / 7.4, OFFICE, '500 pupils / 7.4 NCES'),
    (CV, 0x03850000, 'Large elementary school', 3000 / 7.4, OFFICE, '3,000 pupils / 7.4 NCES'),
    (CV, 0x03170000, 'High school', 750 / 7.4, OFFICE, '750 pupils / 7.4 NCES'),
    (CV, 0x03890000, 'Large high school', 4500 / 7.4, OFFICE, '4,500 pupils / 7.4 NCES'),
    (CV, 0x031c0000, 'City college', 7000 / 7.6, OFFICE, '7,000 students / 7.6 NCES-C'),
    (RW, 0x033d0000, 'University', 10000 / 4.4, OFFICE, '10,000 students / 4.4 NCES-C'),
    (CV, 0x03190000, 'Small library', 30000 * 11.4 / 25000, OFFICE, '30,000 people, 11.4 per 25,000 IMLS'),
    (RW, 0x031b0000, 'Main library', 400000 * 11.4 / 25000, OFFICE, '400,000 people, 11.4 per 25,000 IMLS'),
    (RW, 0x033c0000, 'Major art museum', hall(42, 38, 7), OFFICE, '42 x 38 m x 7 floors / 95 HCA'),
    (LM, 0x04b20000, 'Museum of Natural History', hall(136, 128, 8), OFFICE, '136 x 128 m x 8 floors / 95 HCA'),
    # health
    (CV, 0x03110000, 'Clinic', offices(12, 14, 3, 16), OFFICE, '12 x 14 m x 3 floors / 16 HCA professional services'),
    (CV, 0x03130000, 'Large medical center', 48 * 48 * 11 / 186 * 5.5, OFFICE, '48 x 48 m x 11 floors: 136 beds x 5.5 BEDS'),
    (RW, 0x033f0000, 'Disease research center', offices(36, 50, 8, 50), PRIME, '36 x 50 m x 8 floors / 50 HCA research'),
    # police, fire, jails
    (CV, 0x03880000, 'Police kiosk', RELIEF / 0.7, OFFICE, 'one post all year, RELIEF'),
    (CV, 0x030c0000, 'Small police station', 4 * RELIEF / 0.7, OFFICE, '4 cars RELIEF'),
    (CV, 0x030f0000, 'Large police station', 36 * RELIEF / 0.7, OFFICE, '36 cars RELIEF'),
    (CV, 0x03860000, 'Deluxe police station', 36 * RELIEF / 0.7, OFFICE, 'as the 36-car station: estimate'),
    (CV, 0x03100000, 'Small fire station', 2 * 4 * RELIEF, OFFICE, '2 engines x 4 RELIEF'),
    (CV, 0x030b0000, 'Large fire station', 4 * 4 * RELIEF, OFFICE, '4 engines x 4 RELIEF'),
    (CV, 0x038e0000, 'Airport fire station', 4 * 4 * RELIEF, OFFICE, 'as the 4-engine station: estimate'),
    (CV, 0x03370000, 'Jail', 1000 / 4 * 211.8 / 164.8, OFFICE, '1,000 inmates / 4 per officer, all staff BJS'),
    (RW, 0x03380000, 'Prison', 3000 / 5 * 211.8 / 164.8, OFFICE, "3,000 prisoners / 5 per guard, all staff as a jail's BJS"),
    # government
    (RW, 0x03c00000, 'City hall (small)', offices(46, 22, 11), OFFICE, '46 x 22 m x 11 floors / 12 HCA public sector'),
    (RW, 0x03c10000, 'City hall (medium)', offices(46, 34, 11), OFFICE, '46 x 34 m x 11 floors / 12 HCA'),
    (RW, 0x03c20000, 'City hall (large)', offices(46, 50, 10), OFFICE, '46 x 50 m x 10 floors / 12 HCA'),
    (RW, 0x03310000, 'Bureau of Bureaucracy', offices(63, 63, 14), OFFICE, '63 x 63 m x 14 floors / 12 HCA'),
    (RW, 0x03220000, 'Courthouse', offices(46, 22, 8), OFFICE, '46 x 22 m x 8 floors / 12 HCA'),
    (RW, 0x031f0000, "Mayor's house", 5, SHOP, 'estimate: household staff'),
    (LM, 0x04df0000, 'US Capitol', 66800 * 0.8 / 12, OFFICE, '66,800 m2 (Architect of the Capitol, 16.5 acres) / 12 HCA'),
    (LM, 0x04e10000, 'White House', 5110 * 0.8 / 12, PRIME, '55,000 sq ft (White House Historical Association) / 12 HCA'),
    (LM, 0x04c70000, 'Rotes Rathaus', offices(52, 48, 4), OFFICE, '52 x 48 m x 4 floors / 12 HCA'),
    # rewards and special buildings
    (RW, 0x03440000, 'Minor league stadium', 100, SHOP, 'estimate: year-round staff, not match-day casuals'),
    (RW, 0x03280000, 'Major league stadium', 400, SHOP, 'estimate: year-round staff, not match-day casuals'),
    (RW, 0x03330000, 'Radio station', 30, PRIME, 'estimate'),
    (RW, 0x03340000, 'TV station', offices(46, 46, 1, 11), PRIME, '46 x 46 m x 1 floor / 11 HCA media'),
    (RW, 0x033e0000, 'Movie studio', 26 * 26 * 3 / 30, PRIME, '26 x 26 m x 3 floors / 30 HCA studio'),
    (RW, 0x031e0000, 'House of worship', 3, OFFICE, 'median 3 full-time staff (National Congregations Study)'),
    (RW, 0x03760000, 'House of worship 2', 3, OFFICE, 'median 3 full-time staff'),
    (RW, 0x03770000, 'House of worship 3', 3, OFFICE, 'median 3 full-time staff'),
    (RW, 0x03780000, 'House of worship 4', 3, OFFICE, 'median 3 full-time staff'),
    (RW, 0x032c0000, "Farmers' market", 48 * 24 / 17.5, SHOP, 'half of its 48 x 48 m lot / 17.5 HCA food store'),
    (RW, 0x032d0000, 'Tourist trap', offices(36, 14, 2, 17.5), SHOP, '36 x 14 m x 2 floors / 17.5 HCA retail'),
    (RW, 0x03420000, 'Missile range', 100, PLANT, 'estimate'),
    (RW, 0x03410000, 'Toxic waste dump', 40 * 40 / 95, PLANT, '40 x 40 m / 95 HCA storage'),
    (RW, 0x03270000, 'Country club', 44 * 28 * 2 / 65, SHOP, '44 x 28 m x 2 floors / 65 HCA fitness'),
    (RW, 0x03360000, 'State fair', 50, SHOP, 'estimate: year-round staff'),
    (RW, 0x03390000, 'Zoo', 290, SHOP, "the US National Zoo's 290 (2002, National Academies, Animal Care and Management)"),
    (RW, 0x03430000, 'Convention center', hall(64, 80, 2), SHOP, '64 x 80 m x 2 floors / 95 HCA'),
    (RW, 0x03810000, 'Resort hotel', 48 * 32 * 12 / 50 / 2, SHOP, '48 x 32 m x 12 floors, 50 m2 a bed (estimate), 1 per 2 beds HCA'),
    (RW, 0x03320000, 'Stock exchange', offices(48, 60, 8, 10), PRIME, '48 x 60 m x 8 floors / 10 HCA finance'),
    (RW, 0x03460000, 'Army base', 500, OFFICE, 'estimate'),
    (RW, 0x03840000, 'Space port', 2744, TECH, "Kennedy Space Center's 2,744 launch provider staff (NASA, FY2021)"),
    (RW, 0x033a0000, 'Casino', hall(64, 64, 36, 70), SHOP, '64 x 64 m x 36 floors / 70 HCA entertainment'),
    (RW, 0x032b0000, 'Opera house', hall(44, 50, 9), SHOP, '44 x 50 m x 9 floors / 95 HCA'),
    # power and recycling
    (UT, 0x1f4d0000, 'Coal power plant', power(600, COAL), PLANT, '600 MW EPA'),
    (UT, 0x1f430000, 'Natural gas power plant', power(300, GAS), PLANT, '300 MW EPA combined cycle'),
    (UT, 0x1f420000, 'Oil power plant', power(700, PEAK), PLANT, '700 MW as an EPA gas turbine: estimate'),
    (UT, 0x1f470000, 'Waste-to-energy plant', power(500, COAL), PLANT, '500 MW as an EPA coal plant: estimate'),
    (UT, 0x1f3f0000, 'Nuclear power plant', 328 + 0.3235 * 1600, TECH, '1,600 MW EPA appendix II'),
    (UT, 0x1f460000, 'Hydrogen power plant', 328 + 0.3235 * 5000, TECH, '5,000 MW as a nuclear plant: estimate'),
    (UT, 0x1f440000, 'Solar power plant', power(500, SOLAR), PLANT, '500 MW EPA'),
    (UT, 0x1f450000, 'Wind turbine', power(20, WIND), PLANT, '20 MW EPA'),
    (UT, 0x03680000, 'Recycling center', 44 * 32 / 36, PLANT, '44 x 32 m / 36 HCA industrial'),
    # stations and ferries
    (UT, 0x03980000, 'Grand rail station', offices(108, 20, 1, 17.5), SHOP, '108 x 20 m / 17.5 HCA retail'),
    (UT, 0x035b0000, 'Passenger rail station', 2 * RELIEF, SHOP, '2 posts all year, RELIEF'),
    (UT, 0x03590000, 'Subway station', RELIEF, SHOP, 'one post all year, RELIEF'),
    (UT, 0x038d0000, 'Monorail station', RELIEF, SHOP, 'one post all year, RELIEF'),
    (UT, 0x03830000, 'Light rail station', RELIEF, SHOP, 'one post all year, RELIEF'),
    (UT, 0x038b0000, 'Passenger ferry terminal', RELIEF, SHOP, 'one post all year, RELIEF'),
    (UT, 0x03820000, 'Ferry terminal', RELIEF, SHOP, 'one post all year, RELIEF'),
    # landmarks: office towers
    (LM, 0x04d40000, 'Empire State Building', offices(128, 60, 124), PRIME, '128 x 60 m x 124 floors / 12 HCA'),
    (LM, 0x04d30000, 'Chrysler Building', offices(62, 62, 101), PRIME, '62 x 62 m x 101 floors / 12 HCA'),
    (LM, 0x04d00000, 'John Hancock Center', offices(84, 52, 106), PRIME, '84 x 52 m x 106 floors / 12 HCA'),
    (LM, 0x04c40000, 'Bank of China Tower', offices(60, 60, 93), PRIME, '60 x 60 m x 93 floors / 12 HCA'),
    (LM, 0x10030000, 'Bank of America', offices(79, 47, 55), PRIME, '79 x 47 m x 55 floors / 12 HCA'),
    (LM, 0x04b00000, 'Seafirst Tower', offices(58, 67, 54), PRIME, '58 x 67 m x 54 floors / 12 HCA'),
    (LM, 0x04d80000, 'Smith Tower', offices(45, 35, 32), PRIME, '45 x 35 m x 32 floors / 12 HCA'),
    (LM, 0x04dc0000, 'California Plaza', offices(88, 124, 12), PRIME, '88 x 124 m x 12 floors / 12 HCA'),
    # landmarks: visitor places with rooms
    (LM, 0x04d50000, 'Guggenheim Museum', hall(77, 48, 17), OFFICE, '77 x 48 m x 17 floors / 95 HCA'),
    (LM, 0x04ab0000, 'Lincoln Center', hall(97, 86, 10), SHOP, '97 x 86 m x 10 floors / 95 HCA'),
    (LM, 0x10020000, 'Palace of Fine Arts', hall(45, 38, 7), SHOP, '45 x 38 m x 7 floors / 95 HCA'),
    (LM, 0x04d70000, 'Independence Hall', hall(30, 24, 2), SHOP, '30 x 24 m x 2 floors / 95 HCA'),
    (LM, 0x04cf0000, 'Faneuil Hall', hall(24, 30, 3), SHOP, '24 x 30 m x 3 floors / 95 HCA'),
    (LM, 0x04da0000, 'Alamo', hall(26, 32, 3), SHOP, '26 x 32 m x 3 floors / 95 HCA'),
    (LM, 0x04c50000, 'Tower of London', hall(33, 36, 6), SHOP, '33 x 36 m x 6 floors / 95 HCA'),
    (LM, 0x04c90000, 'Hagia Sophia', hall(80, 65, 1), SHOP, '80 x 65 m, one hall / 95 HCA'),
    (LM, 0x04ce0000, "St Basil's Cathedral", hall(54, 64, 1), SHOP, '54 x 64 m, one floor / 95 HCA'),
    (LM, 0x04cc0000, 'Taj Mahal', hall(64, 64, 1), SHOP, '64 x 64 m, one floor / 95 HCA'),
    (LM, 0x03260000, 'Alcatraz', hall(78, 160, 2), SHOP, '78 x 160 m x 2 floors / 95 HCA'),
    (LM, 0x04c80000, 'Palacio Real', hall(73, 73, 7), SHOP, '73 x 73 m x 7 floors / 95 HCA'),
    (LM, 0x04bf0000, 'Amalienborg', 150, SHOP, 'estimate: royal household and museum'),
    (LM, 0x04a20000, 'Neuschwanstein', 80, SHOP, 'estimate'),
    # landmarks: sights
    (LM, 0x04db0000, 'CN Tower', 200, SHOP, 'estimate: tower with restaurant and shops'),
    (LM, 0x04ca0000, 'Tokyo Tower', 200, SHOP, 'estimate: tower with restaurant and shops'),
    (LM, 0x04c60000, 'Fernsehturm', 200, SHOP, 'estimate: tower with restaurant and shops'),
    (LM, 0x04d60000, 'Statue of Liberty', 50, SHOP, 'estimate'),
    (LM, 0x04d90000, 'Gateway Arch', 50, SHOP, 'estimate'),
    (LM, 0x04e00000, 'Washington Monument', 50, SHOP, 'estimate'),
    (LM, 0x04de0000, 'Lincoln Memorial', 20, SHOP, 'estimate'),
    (LM, 0x04dd0000, 'Jefferson Memorial', 20, SHOP, 'estimate'),
    (LM, 0x04cb0000, 'Great Pyramid', 20, SHOP, 'estimate: guards and guides'),
    (LM, 0x04d10000, 'Sphinx', 20, SHOP, 'estimate: guards and guides'),
    (LM, 0x04cd0000, 'Big Ben', 10, SHOP, 'estimate'),
    (LM, 0x10010000, 'Coit Tower', 10, SHOP, 'estimate'),
]

# The private schools keep the game's split (10 / 19 / 4 for 1,000 pupils) scaled, so that the staff still follows the
# students with the Private School Funding Sliders on (which multiply the counts before this does).
PRIVATE_SCHOOLS = [0x03180000, 0x03790000, 0x037a0000]
PRIVATE_SHIPPED = (10, 19, 4)
PRIVATE_JOBS = whole(1000 / 7.4)


def dropped(first, other):
    """cSC4Lot::UpdateJobs compares jobs $$ and $$$ with jobs $ and ignores a difference of a tenth or less."""
    return other > 0 and abs(other - first) * 10 <= max(other, first)


def split(total, shares):
    """The total in three whole counts by the shares (largest remainders), then none within a tenth of jobs $."""
    total = min(whole(total), CAP)
    parts = [total * s / 100 for s in shares]
    jobs = [int(p) for p in parts]
    for i in sorted(range(3), key=lambda i: jobs[i] - parts[i])[:total - sum(jobs)]:
        jobs[i] += 1
    while dropped(jobs[0], jobs[1]) or dropped(jobs[0], jobs[2]):
        i = 1 if dropped(jobs[0], jobs[1]) else 2
        step = -1 if jobs[i] <= jobs[0] else 1
        jobs[i] += step
        jobs[0] -= step
    return jobs


HEAD = '''// Generated by tools/mods/realistic_rules.py (the sources are named there): the jobs $ / $$ / $$$ of the buildings a
// player places, for the Realistic City mod. Only those three counts of a building's pairs are set.
#include "app/RealisticRules.h"

namespace native::mods {

namespace {

constexpr std::uint32_t kJobPairs = 0x27812841;

Rule Jobs(std::uint32_t group, std::uint32_t instance, int low, int medium, int high) {
    Rule r;
    r.op = Rule::SetPairs;
    r.select.group = group;
    r.select.instances = {instance};
    r.property = kJobPairs;
    r.values = {0x2010, double(low), 0x2020, double(medium), 0x2030, double(high)};
    return r;
}

}  // namespace

std::vector<Rule> RealisticWorkforces() {
    std::vector<Rule> rules;
'''


def main(out):
    lines = []
    for group, instance, name, total, shares, how in ROWS:
        a, b, c = split(total, shares)
        lines.append('    // %s: %s = %s\n    rules.push_back(Jobs(0x%08x, 0x%08x, %d, %d, %d));\n'
                     % (name, format(a + b + c, ','), how, group, instance, a, b, c))
    factor = PRIVATE_JOBS / sum(PRIVATE_SHIPPED)
    lines.append('    // Private schools: %d = 1,000 pupils / 7.4 NCES, the counts (every second pair) scaled\n'
                 '    for (std::uint32_t instance : {%s}) {\n'
                 '        Rule r;\n        r.op = Rule::Scale;\n        r.select.group = 0x%08x;\n'
                 '        r.select.instances = {instance};\n        r.property = kJobPairs;\n'
                 '        r.factor = %d.0 / %d;\n        r.first = 1;\n        r.stride = 4;\n        r.onlyIfPresent = true;\n'
                 '        r.followsAmount = false;   // whole whatever the mod\'s slider says\n'
                 '        rules.push_back(r);\n    }\n'
                 % (PRIVATE_JOBS, ', '.join('0x%08xu' % i for i in PRIVATE_SCHOOLS), RW, PRIVATE_JOBS, sum(PRIVATE_SHIPPED)))
    assert [whole(n * factor) for n in PRIVATE_SHIPPED] == [41, 78, 16]
    with open(out, 'w') as f:
        f.write(HEAD + ''.join(lines) + '    return rules;\n}\n\n}  // namespace native::mods\n')
    print('%d buildings set, %d private schools scaled' % (len(ROWS), len(PRIVATE_SCHOOLS)))


if __name__ == '__main__':
    main(sys.argv[1])
