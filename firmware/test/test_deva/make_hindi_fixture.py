#!/usr/bin/env python3
"""Builds test/test_deva/hindi.epub: a 2-chapter EPUB 3 in Hindi/Sanskrit (language hi) for the Devanagari tests.
The text is Tulsidas (16th century, public domain): the opening Sanskrit verses of the Ramcharitmanas and the first
chaupais of the Hanuman Chalisa. It was chosen for its conjunct coverage: kssa (सूक्ष्म), tra (पुत्र, चरित्र), jnya (ज्ञान),
shra (श्री), reph (वर्णानाम्, कर्त्तारौ), the short-i matra (बिक्रम), nukta (बड़ाई), candrabindu (काँधे), halant clusters
(स्वान्तःस्थ), plus Latin words inside the same paragraph to exercise the font fallback.
Reuses the helpers of test/fixtures. Run from anywhere; output is byte-reproducible."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "fixtures"))
import make_fixtures as mf  # noqa: E402

C0_TITLE = "वंदना"
C0 = [
    "Selections from Tulsidas (16th century, public domain). Rama (राम) and Hanuman (हनुमान) in one paragraph.",
    "वर्णानामर्थसङ्घानां रसानां छन्दसामपि। मङ्गलानां च कर्त्तारौ वन्दे वाणीविनायकौ॥१॥",
    "भवानीशङ्करौ वन्दे श्रद्धाविश्वासरूपिणौ। याभ्यां विना न पश्यन्ति सिद्धाः स्वान्तःस्थमीश्वरम्॥२॥",
    "श्रीगुरु चरन सरोज रज निज मनु मुकुरु सुधारि। बरनउँ रघुबर बिमल जसु जो दायकु फल चारि॥",
    "बुद्धिहीन तनु जानिके सुमिरौं पवन कुमार। बल बुद्धि बिद्या देहु मोहिं हरहु कलेस बिकार॥",
]
C1_TITLE = "चौपाई"
C1 = [
    "जय हनुमान ज्ञान गुन सागर। जय कपीस तिहुँ लोक उजागर॥१॥",
    "रामदूत अतुलित बल धामा। अंजनिपुत्र पवनसुत नामा॥२॥",
    "महाबीर बिक्रम बजरंगी। कुमति निवार सुमति के संगी॥३॥",
    "कंचन बरन बिराज सुबेसा। कानन कुंडल कुंचित केसा॥४॥",
    "हाथ बज्र औ ध्वजा बिराजै। काँधे मूँज जनेऊ साजै॥५॥",
    "संकर सुवन केसरीनंदन। तेज प्रताप महा जग बंदन॥६॥",
    "बिद्यावान गुनी अति चातुर। राम काज करिबे को आतुर॥७॥",
    "प्रभु चरित्र सुनिबे को रसिया। राम लखन सीता मन बसिया॥८॥",
    "सूक्ष्म रूप धरि सियहिं दिखावा। बिकट रूप धरि लंक जरावा॥९॥",
    "भीम रूप धरि असुर सँहारे। रामचंद्र के काज सँवारे॥१०॥",
    "लाय सजीवन लखन जियाए। श्रीरघुबीर हरषि उर लाए॥११॥",
    "रघुपति कीन्ही बहुत बड़ाई। तुम मम प्रिय भरतहि सम भाई॥१२॥",
    "सहस बदन तुम्हरो जस गावैं। अस कहि श्रीपति कंठ लगावैं॥१३॥",
    "सनकादिक ब्रह्मादि मुनीसा। नारद सारद सहित अहीसा॥१४॥",
    "जम कुबेर दिगपाल जहाँ ते। कबि कोबिद कहि सके कहाँ ते॥१५॥",
    "आपन तेज सम्हारो आपै। तीनों लोक हाँक तें काँपै॥१६॥",
    "भूत पिसाच निकट नहिं आवै। महाबीर जब नाम सुनावै॥१७॥",
]

# A long third chapter (the chaupais again, 6 times) so a size change moves page boundaries.
C2_TITLE = "पाठ"
C2 = [p + (" " if k else "") for k in range(6) for p in C1]

items = ['<item id="c0" href="c0.xhtml" media-type="application/xhtml+xml"/>',
         '<item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>',
         '<item id="c2" href="c2.xhtml" media-type="application/xhtml+xml"/>']
opf = mf.opf("3.0", "Tulsidas Selections", items, ["c0", "c1", "c2"], nav=True).replace(
    "<dc:language>en</dc:language>", "<dc:language>hi</dc:language>").replace("Fixture Author", "Tulsidas")
files = [("META-INF/container.xml", mf.CONTAINER),
         ("OEBPS/content.opf", opf),
         ("OEBPS/nav.xhtml", mf.nav_doc([("c0.xhtml", C0_TITLE), ("c1.xhtml", C1_TITLE), ("c2.xhtml", C2_TITLE)])),
         ("OEBPS/c0.xhtml", mf.xhtml(C0_TITLE, C0)),
         ("OEBPS/c1.xhtml", mf.xhtml(C1_TITLE, C1)),
         ("OEBPS/c2.xhtml", mf.xhtml(C2_TITLE, C2))]
out = os.path.join(HERE, "hindi.epub")
mf.write_zip(out, files)
print("wrote", out, os.path.getsize(out), "bytes")
