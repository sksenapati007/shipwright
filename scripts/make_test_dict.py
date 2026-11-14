#!/usr/bin/env python3
"""Builds the tiny StarDict test dictionaries under firmware/test/fixtures/dict/ (Phase 7.5, task R2).

Three dictionaries, all with text written for this project (public domain, CC0):
  shipdict     plain .dict, sametypesequence=m, 32-bit offsets
  shipdict_dz  the same entries as dictzip (.dict.dz, 512-byte chunks so lookups cross chunk borders)
  markup       sametypesequence=h (HTML definitions), exercises the tag stripper
Output is deterministic (no timestamps), so rerunning leaves the fixtures byte-identical.

Usage: python3 scripts/make_test_dict.py [outdir]
"""
import os
import struct
import sys
import zlib

SHIP = {
    "anchor": "A heavy iron tool on a chain or rope. It is dropped to the sea floor so a ship stays where it is.",
    "bow": "The front end of a ship.",
    "captain": "The person in command of a ship.",
    "cargo": "The goods carried by a ship, an aircraft or a lorry.",
    "chandler": "A person who sells supplies and equipment for ships, such as rope, lamps and tar.",
    "chart": "A map made for sailors. It shows coasts, depths of water, rocks and safe routes.",
    "crew": "The people who work on a ship.",
    "deck": "A floor of a ship. The top deck is open to the sky.",
    "Harbour": "A sheltered place where ships can tie up or stay safe from storms. Also spelled harbor.",
    "helm": "The wheel or tiller used to steer a ship.",
    "hull": "The body of a ship, without its masts and sails.",
    "keel": "The long beam along the bottom of a ship, from front to back. It keeps the ship steady and upright.",
    "mast": "A tall pole that holds up the sails of a ship.",
    "noon": "Twelve o'clock in the middle of the day.",
    "quay": "A stone or metal platform beside the water where ships are loaded and unloaded. Said like key.",
    "rope": "A thick, strong cord made by twisting many fibres together.",
    "sail": "A large sheet of cloth that catches the wind and drives a boat along.",
    "secret": "Something that is kept hidden, or known by only a few people.",
    "ship": "A large boat that carries people or goods across the sea.",
    "smoke": "The grey or black cloud that rises from something burning.",
    "stern": "The back end of a ship.",
    "swell": "A long, rolling wave that moves across the open sea without breaking.\n"
             "1. A slow rise and fall of the sea, felt on board as a gentle rocking.\n"
             "2. To grow bigger or fuller, as a sail does when the wind fills it.\n"
             "3. A gradual increase in sound, as when a choir sings louder and louder.\n"
             "Sailors judge the size of a swell by how far apart the crests are and how high they climb above the "
             "troughs between them. A long, low swell can run for hundreds of miles from the storm that made it, "
             "so a calm morning at sea may still hold a heavy roll left over from weather far over the horizon. "
             "Old charts and logbooks often record the direction and period of the swell, since it told a captain "
             "which way the wind had blown days before and where land might lie.\n"
             "Swell is not the same as sea. Sea is the short, steep, choppy wave that the local wind raises and "
             "that dies away soon after the wind does. Swell is what is left when the waves have travelled out of "
             "the place where they were made: smoother, longer, and far more regular. Where a swell meets a "
             "shoaling coast it steepens, slows and finally breaks as surf, which is why a beach can be wild on a "
             "windless day. Sailing ships in the days before radio read the swell as a kind of slow message, and a "
             "sudden change in its direction or height was taken as a warning that weather was on the way.\n"
             "See also: tide, wind.",
    "tide": "The rise and fall of the sea, twice in about every twenty-five hours, caused by the pull of the moon.",
    "timber": "Trees that have been cut down to make planks, beams and other things for building.",
    "wind": "Air that moves across the land or sea, sometimes gently and sometimes with great force.",
}

MARKUP = {
    "alpha": "<p><b>alpha</b> &mdash; the first letter of the Greek alphabet.</p><ul><li>used in science</li>"
             "<li>used in maths &amp; logic</li></ul>",
    "beta": "<i>beta</i><br/>The second letter &lt;&#946;&gt; of the Greek alphabet.",
    "gamma": "The third letter.<br>Used for a kind of ray.",
}


def sort_key(w):
    # StarDict order: ASCII case-insensitive, ties broken by plain byte comparison.
    return (w.lower().encode(), w.encode())


def build_idx(entries, blobs):
    idx = bytearray()
    for w in sorted(entries, key=sort_key):
        off, size = blobs[w]
        idx += w.encode() + b"\0" + struct.pack(">II", off, size)
    return bytes(idx)


def build(entries):
    dict_data = bytearray()
    blobs = {}
    for w in sorted(entries, key=sort_key):
        d = entries[w].encode()
        blobs[w] = (len(dict_data), len(d))
        dict_data += d
    return bytes(dict_data), build_idx(entries, blobs)


def ifo(name, count, idx_size, seq):
    return ("StarDict's dict ifo file\nversion=2.4.2\nbookname=%s\nwordcount=%d\nidxfilesize=%d\n"
            "sametypesequence=%s\nauthor=Shipwright test fixture\ndescription=Public domain test dictionary\n"
            % (name, count, idx_size, seq)).encode()


def dictzip(data, chunk=512):
    """dictzip = gzip with an 'RA' extra field listing the compressed size of each independently inflatable chunk."""
    chunks = []
    for i in range(0, len(data), chunk):
        c = zlib.compressobj(9, zlib.DEFLATED, -15)
        piece = c.compress(data[i:i + chunk])
        piece += c.flush(zlib.Z_FINISH if i + chunk >= len(data) else zlib.Z_FULL_FLUSH)
        chunks.append(piece)
    ra = struct.pack("<HHH", 1, chunk, len(chunks)) + b"".join(struct.pack("<H", len(c)) for c in chunks)
    extra = b"RA" + struct.pack("<H", len(ra)) + ra
    head = b"\x1f\x8b\x08\x04" + struct.pack("<I", 0) + b"\x02\x03" + struct.pack("<H", len(extra)) + extra
    body = b"".join(chunks)
    return head + body + struct.pack("<II", zlib.crc32(data) & 0xFFFFFFFF, len(data) & 0xFFFFFFFF)


def write(out, name, files):
    d = os.path.join(out, name)
    os.makedirs(d, exist_ok=True)
    for fn, data in files.items():
        with open(os.path.join(d, fn), "wb") as f:
            f.write(data)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "firmware", "test", "fixtures", "dict")
    data, idx = build(SHIP)
    write(out, "shipdict", {"shipdict.ifo": ifo("Ship Words", len(SHIP), len(idx), "m"),
                            "shipdict.idx": idx, "shipdict.dict": data})
    write(out, "shipdict_dz", {"shipdict.ifo": ifo("Ship Words (dictzip)", len(SHIP), len(idx), "m"),
                               "shipdict.idx": idx, "shipdict.dict.dz": dictzip(data)})
    mdata, midx = build(MARKUP)
    write(out, "markup", {"markup.ifo": ifo("Markup Words", len(MARKUP), len(midx), "h"),
                          "markup.idx": midx, "markup.dict": mdata})
    print("wrote", os.path.normpath(out))


if __name__ == "__main__":
    main()
