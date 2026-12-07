"""Build rapport.pdf from rapport.md: Markdown → HTML (Mermaid rendered in headless Chrome) → PDF.
   python docs/rapport/build_pdf.py        (needs: pip install markdown ; Google Chrome)"""
import html, re, shutil, subprocess, sys
from pathlib import Path
import markdown

HERE = Path(__file__).resolve().parent
src = (HERE / "rapport.md").read_text(encoding="utf-8")
fm, body = re.match(r"^---\n(.*?)\n---\n(.*)$", src, re.S).groups()
meta = dict(re.findall(r'^(\w+):\s*"(.*)"$', fm, re.M))

mermaid = []
def keep(m):
    mermaid.append(m.group(1)); return f"\n\nMERMAID{len(mermaid) - 1}\n\n"
body = re.sub(r"```mermaid\n(.*?)```", keep, body, flags=re.S)
out = markdown.markdown(body, extensions=["tables", "fenced_code", "toc", "sane_lists"], extension_configs={"toc": {"toc_depth": "1"}})
for i, code in enumerate(mermaid):
    out = out.replace(f"<p>MERMAID{i}</p>", f'<div class="fig"><pre class="mermaid">{html.escape(code)}</pre></div>')
out = re.sub(r'(<h([23])[^>]*>[^\n]*?</h\2>)\s*(<div class="fig">.*?</div>)', r'<div class="keep">\1\3</div>', out, flags=re.S)  # heading stays with its diagram
out = re.sub(r'<p><img alt="([^"]+)" src="([^"]+)" ?/?></p>', r'<figure><img src="\2"><figcaption>\1</figcaption></figure>', out)
authors = "".join(f"<li>{a.strip()}</li>" for a in meta["authors"].split("·"))
cover = f"""<section class="cover"><div class="school">Institut National des Sciences Appliquées et de Technologie (INSAT)<br>Filière Réseaux & Télécommunications — 3<sup>e</sup> année</div>
<div class="kind">Compte rendu de mini-projet — Smart Devices</div><h1 class="t">SentinelDrive</h1>
<div class="sub">Boîtier intelligent de sécurité et de télématique pour véhicule<br>ESP32-S3 · MQTT · IA embarquée · Vision par ordinateur · AWS</div>
<div class="by">Réalisé par</div><ul class="authors">{authors}</ul><div class="by">Encadré par</div><div class="sup">M. Emir Damergi</div><div class="year">Année universitaire 2026 – 2027</div>
<div class="repo">github.com/Mabroukimohamedyassine/sentineldrive</div></section>"""
doc = f"""<!doctype html><html lang="fr"><head><meta charset="utf-8"><title>{meta['title']}</title><style>
@page {{ size: A4; margin: 18mm 16mm 18mm 16mm; }}
body {{ font: 10.5pt/1.5 "Segoe UI", Calibri, Arial, sans-serif; color: #1b1f24; }}
h1 {{ font-size: 17pt; color: #0b4f8a; border-bottom: 2px solid #0b4f8a; padding-bottom: 3px; margin-top: 0; page-break-before: always; }}
h2 {{ font-size: 13pt; color: #0b4f8a; margin-top: 18px; }} h3 {{ font-size: 11pt; }}
table {{ border-collapse: collapse; width: 100%; margin: 8px 0 12px; font-size: 9pt; page-break-inside: avoid; }}
th, td {{ border: 1px solid #c9d1d9; padding: 3px 6px; vertical-align: top; }} th {{ background: #e8f0f8; text-align: left; }}
tr:nth-child(even) td {{ background: #f7f9fb; }}
code {{ font: 8.8pt Consolas, monospace; background: #f1f3f5; padding: 0 3px; border-radius: 3px; }}
pre:not(.mermaid) {{ background: #f1f3f5; padding: 8px; font-size: 8.5pt; white-space: pre-wrap; page-break-inside: avoid; }}
pre code {{ background: none; padding: 0; }}
.fig {{ text-align: center; page-break-inside: avoid; margin: 10px 0; }} .fig svg {{ max-width: 100%; max-height: 170mm; }} .keep {{ break-inside: avoid; }} h2, h3 {{ break-after: avoid; }}
figure {{ text-align: center; margin: 10px 0; page-break-inside: avoid; }} figure img {{ max-width: 100%; max-height: 120mm; border: 1px solid #c9d1d9; }}
figcaption {{ font-size: 9pt; color: #57606a; font-style: italic; margin-top: 4px; }}
td img {{ width: 100%; }} hr {{ display: none; }} a {{ color: #0b4f8a; }}
.cover {{ height: 255mm; display: flex; flex-direction: column; align-items: center; justify-content: center; text-align: center; }}
.cover .school {{ font-size: 11pt; color: #57606a; margin-bottom: 40mm; }} .cover .kind {{ font-size: 12pt; letter-spacing: 1px; text-transform: uppercase; color: #0b4f8a; }}
.cover h1.t {{ font-size: 40pt; border: none; page-break-before: avoid; margin: 6mm 0 2mm; color: #0b4f8a; }}
.cover .sub {{ font-size: 13pt; margin-bottom: 30mm; }} .cover .by {{ font-size: 10pt; color: #57606a; text-transform: uppercase; letter-spacing: 1px; }}
.cover ul.authors {{ list-style: none; padding: 0; font-size: 13pt; font-weight: 600; line-height: 1.8; }}
.cover .sup {{ font-size: 12pt; font-weight: 600; }} .toc ul {{ list-style: none; padding-left: 14px; }} .toc > ul {{ padding-left: 0; }} .toc li {{ margin: 2px 0; }} .toc a {{ text-decoration: none; }}
.cover .year {{ margin-top: 25mm; font-size: 11pt; }} .cover .repo {{ font-size: 9pt; color: #57606a; margin-top: 3mm; }}
</style></head><body>{cover}{out}
<script src="https://cdn.jsdelivr.net/npm/mermaid@11/dist/mermaid.min.js"></script>
<script>mermaid.initialize({{startOnLoad: false, theme: "neutral", flowchart: {{htmlLabels: true}}, securityLevel: "loose"}});
mermaid.run().then(() => document.title += " ✓");</script></body></html>"""
(HERE / "rapport.html").write_text(doc, encoding="utf-8")
chrome = next((p for p in [r"C:\Program Files\Google\Chrome\Application\chrome.exe", shutil.which("google-chrome") or "", shutil.which("chromium") or ""] if p and Path(p).exists()), None)
if not chrome:
    sys.exit("rapport.html written; Chrome not found for PDF")
subprocess.run([chrome, "--headless=new", "--disable-gpu", "--no-pdf-header-footer", "--virtual-time-budget=30000",
                "--run-all-compositor-stages-before-draw", f"--print-to-pdf={HERE / 'rapport.pdf'}", (HERE / "rapport.html").as_uri()],
               check=True, capture_output=True)
print("written", HERE / "rapport.pdf")
