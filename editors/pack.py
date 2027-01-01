#!/usr/bin/env python3
"""Packs the files for VS Code and its relatives, and for Sublime Text, into one file each, which they can install:

  python3 editors/pack.py [FOLDER]       default: build

  FOLDER/huz.vsix                code --install-extension build/huz.vsix
  FOLDER/huz.sublime-package     goes into the folder "Installed Packages" of Sublime Text
"""
import json, os, plistlib, sys, zipfile
from xml.sax.saxutils import escape, quoteattr

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GRAMMAR = os.path.join(HERE, "huz.tmLanguage.json")

MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011">
  <Metadata>
    <Identity Language="en-US" Id={name} Version={version} Publisher={publisher}/>
    <DisplayName>{displayName}</DisplayName>
    <Description xml:space="preserve">{description}</Description>
    <Categories>{categories}</Categories>
    <Properties><Property Id="Microsoft.VisualStudio.Code.Engine" Value={engine}/></Properties>
  </Metadata>
  <Installation><InstallationTarget Id="Microsoft.VisualStudio.Code"/></Installation>
  <Dependencies/>
  <Assets><Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true"/></Assets>
</PackageManifest>
"""
TYPES = """<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">{}</Types>
"""


def read(path):
    with open(path, "rb") as f:
        return f.read()


def pack(path, files):
    with zipfile.ZipFile(path, "w") as z:
        for name, data in files.items():  # the date is fixed, so that the same files give the same bytes
            z.writestr(zipfile.ZipInfo(name, (2027, 1, 1, 0, 0, 0)), data, zipfile.ZIP_DEFLATED)
    print(f"{os.path.relpath(path)}: {os.path.getsize(path):,} bytes")


def vscode():
    folder = os.path.join(HERE, "vscode")
    p = json.loads(read(os.path.join(folder, "package.json")))
    files = {"extension/" + n: read(os.path.join(folder, n)) for n in sorted(os.listdir(folder)) if n.endswith((".js", ".json"))}
    files["extension/huz.tmLanguage.json"] = read(GRAMMAR)
    files["extension/LICENSE.txt"] = read(os.path.join(ROOT, "LICENSE"))
    manifest = MANIFEST.format(categories=escape(",".join(p["categories"])), engine=quoteattr(p["engines"]["vscode"]),
                               **{k: quoteattr(p[k]) for k in ("name", "version", "publisher")},
                               **{k: escape(p[k]) for k in ("displayName", "description")})
    kinds = {os.path.splitext(n)[1] for n in files} | {".vsixmanifest"}
    types = TYPES.format("".join(f'<Default Extension="{k}" ContentType="application/octet-stream"/>' for k in sorted(kinds)))
    return {"extension.vsixmanifest": manifest, "[Content_Types].xml": types, **files}


def sublime():
    """Sublime Text reads the same grammar as a property list. It lists everything called entity.name as a symbol of the
    file, so a call gets its name for calls."""
    def change(x):
        if isinstance(x, dict):
            return {k: change(v) for k, v in x.items() if k not in ("$schema", "comment")}
        if isinstance(x, list):
            return [change(v) for v in x]
        return x.replace("entity.name.function.call", "variable.function") if isinstance(x, str) else x

    comment = {"scope": "source.huz", "settings": {"shellVariables": [{"name": "TM_COMMENT_START", "value": "# "}]}}
    settings = {"tab_size": 2, "translate_tabs_to_spaces": True, "detect_indentation": False}
    return {"huz.tmLanguage": plistlib.dumps(change(json.loads(read(GRAMMAR)))), "Comments.tmPreferences": plistlib.dumps(comment),
            "huz.sublime-settings": json.dumps(settings, indent=2)}


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build")
    os.makedirs(folder, exist_ok=True)
    pack(os.path.join(folder, "huz.vsix"), vscode())
    pack(os.path.join(folder, "huz.sublime-package"), sublime())


if __name__ == "__main__":
    main()
