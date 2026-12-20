#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds src/tests/npu/runtime/runtime_pins_data.inc from the vendors' archives.

Usage: make_pins.py <folder with the downloaded archives> > runtime_pins_data.inc

Every archive's size and SHA-256 is computed here and checked against what the vendor
publishes (the .sha256 file beside it, or the digest on its release page, written in
EXPECTED below). Then each file the app keeps is read out of its archive and hashed: the
table the app ships lists exactly those files and nothing else. Run it again to change
a pin; the unit test checks the table's shape, the real archives check its contents.
"""
import hashlib, os, re, sys, tarfile, zipfile

D = sys.argv[1]
# ONLY_VENDOR=amd rebuilds just that vendor's rows (the archives of the others needn't be in the folder)
ONLY = os.environ.get("ONLY_VENDOR")
def want(v):
    return ONLY in (None, v)
B = "https://storage.openvinotoolkit.org/repositories/openvino_genai/packages/2026.4.1"

def sha_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

# digests the vendors publish for these archives (OpenVINO: the .sha256 beside each archive;
# the others: the digest GitHub shows on the release page, as recorded by the spikes)
EXPECTED = {
    "onnxruntime-win-arm64-1.30.0.zip": "e53db8a50b23ae35be901cc93428baf997dc8d420333b097b2eae53d3ea9f2d3",
    "onnxruntime-qnn-2.9.0-win-arm64.zip": "c70408d4334c453a2660134a1be492ba827581ad7a3edba7a14cadbe82c0c728",
    "geniex-sdk-windows-arm64-v0.13.0.zip": "18ea485669095ece831584f210ed46417c6b2f26e97ea719ce21a2f574becd98",
    # AMD publishes no digest beside the package: this is the one spike S-A4 recorded from two separate downloads
    "RyzenAI_Deployment.1.9.0.nupkg": "b96db85a612f8ac5579a6684ef8f254b27c6e181df3ab6d86bc98f2c97ffc3e9",
}
for f in os.listdir(D):
    if f.endswith(".sha256"):
        EXPECTED[f[:-7]] = open(os.path.join(D, f)).read().split()[0].lower()

def archive(name, url, fmt):
    p = os.path.join(D, name)
    sha, size = sha_file(p), os.path.getsize(p)
    assert EXPECTED[name] == sha, (name, sha, EXPECTED[name])
    return dict(name=name, url=url, fmt=fmt, sha=sha, size=size, path=p)

class Pin:
    def __init__(self, ident, vendor, os_, arch, distro, rid, version, engine):
        self.ident, self.vendor, self.os, self.arch, self.distro = ident, vendor, os_, arch, distro
        self.rid, self.version, self.engine = rid, version, engine
        self.archives, self.files, self.links = [], [], []

    def add_archive(self, a):
        self.archives.append(a)
        return len(self.archives) - 1

def zip_file(pin, ai, member, install):
    z = zipfile.ZipFile(pin.archives[ai]["path"])
    info = z.getinfo(member)
    assert not info.is_dir()
    pin.files.append((ai, member, install, hashlib.sha256(z.read(member)).hexdigest(), info.file_size))

pins = []

# --- Intel, Windows x64 -------------------------------------------------------------------
if want("intel"):
    p = Pin("openvino_win_x64", "intel", "windows", "x86_64", "", "openvino-genai", "2026.4.1", "runtime/bin/intel64/Release")
    a = p.add_archive(archive("openvino_genai_windows_2026.4.1.0_x86_64.zip", B + "/windows/openvino_genai_windows_2026.4.1.0_x86_64.zip", "zip"))
    z = zipfile.ZipFile(p.archives[a]["path"])
    root = "openvino_genai_windows_2026.4.1.0_x86_64/"
    want = []
    for i in z.infolist():
        if i.is_dir():
            continue
        r = i.filename[len(root):]
        if r.startswith("runtime/bin/intel64/Release/") or r in ("runtime/version.txt", "runtime/npu_compiler_version.txt",
                "docs/licensing/LICENSE", "docs/licensing/LICENSE-GENAI", "runtime/3rdparty/tbb/TBB-LICENSE") \
                or (r.startswith("runtime/3rdparty/tbb/bin/") and "debug" not in r):
            want.append(r)
    for r in sorted(want):
        zip_file(p, a, root + r, r)
    pins.append(p)

# --- Intel, Linux x64 (one archive per distribution) ------------------------------------------
if want("intel"):
    for distro in ("ubuntu22", "ubuntu24", "ubuntu26", "rhel8", "rhel9"):
        name = "openvino_genai_%s_2026.4.1.0_x86_64.tar.gz" % distro
        p = Pin("openvino_linux_%s" % distro, "intel", "linux", "x86_64", distro, "openvino-genai", "2026.4.1", "runtime/lib/intel64")
        a = p.add_archive(archive(name, B + "/linux/" + name, "tgz"))
        t = tarfile.open(p.archives[a]["path"])
        root = "openvino_genai_%s_2026.4.1.0_x86_64/" % distro
        for m in t.getmembers():
            if not m.name.startswith(root):
                continue
            r = m.name[len(root):]
            keep = (r.startswith("runtime/lib/intel64/") and "/pkgconfig/" not in r) or r.startswith("runtime/3rdparty/tbb/lib/") \
                or r in ("runtime/version.txt", "runtime/npu_compiler_version.txt", "docs/licensing/LICENSE",
                         "docs/licensing/LICENSE-GENAI", "runtime/3rdparty/tbb/TBB-LICENSE")
            if not keep:
                continue
            if m.issym():
                # the archive's own links are never unpacked; the app makes these after the files are checked
                assert "/" not in m.linkname, (m.name, m.linkname)
                p.links.append((r, m.linkname))
            elif m.isreg():
                p.files.append((a, m.name, r, hashlib.sha256(t.extractfile(m).read()).hexdigest(), m.size))
            else:
                assert m.isdir(), (m.name, m.type)
        pins.append(p)

# --- Qualcomm, Windows ARM64 -------------------------------------------------------------------
if want("qualcomm"):
    p = Pin("qualcomm_win_arm64", "qualcomm", "windows", "arm64", "", "onnxruntime-qnn-geniex", "1.30.0-2.9.0-0.13.0", "qnn")
    o = p.add_archive(archive("onnxruntime-win-arm64-1.30.0.zip", "https://github.com/microsoft/onnxruntime/releases/download/v1.30.0/onnxruntime-win-arm64-1.30.0.zip", "zip"))
    q = p.add_archive(archive("onnxruntime-qnn-2.9.0-win-arm64.zip", "https://github.com/onnxruntime/onnxruntime-qnn/releases/download/v2.9.0/onnxruntime-qnn-2.9.0-win-arm64.zip", "zip"))
    g = p.add_archive(archive("geniex-sdk-windows-arm64-v0.13.0.zip", "https://github.com/qualcomm/GenieX/releases/download/v0.13.0/geniex-sdk-windows-arm64-v0.13.0.zip", "zip"))
    R = "onnxruntime-win-arm64-1.30.0/"
    zip_file(p, o, R + "lib/onnxruntime.dll", "qnn/onnxruntime.dll")
    zip_file(p, o, R + "LICENSE", "qnn/LICENSE-onnxruntime")
    zip_file(p, o, R + "ThirdPartyNotices.txt", "qnn/ThirdPartyNotices-onnxruntime.txt")
    for n in ("onnxruntime_providers_qnn.dll", "QnnHtp.dll", "QnnHtpPrepare.dll", "QnnSystem.dll",
              "QnnHtpV73Stub.dll", "libQnnHtpV73Skel.so", "libqnnhtpv73.cat",
              "QnnHtpV81Stub.dll", "libQnnHtpV81Skel.so", "libqnnhtpv81.cat", "Qualcomm_LICENSE.pdf"):
        zip_file(p, q, n, "qnn/" + n)
    zip_file(p, q, "LICENSE", "qnn/LICENSE-onnxruntime-qnn")
    zip_file(p, q, "ThirdPartyNotices.txt", "qnn/ThirdPartyNotices-onnxruntime-qnn.txt")
    zg = zipfile.ZipFile(p.archives[g]["path"])
    zip_file(p, g, "sdk-windows-arm64/lib/geniex.dll", "geniex/lib/geniex.dll")
    for i in zg.infolist():
        if i.filename.startswith("sdk-windows-arm64/lib/llama_cpp/") and not i.is_dir():
            zip_file(p, g, i.filename, "geniex/lib/llama_cpp/" + i.filename.rsplit("/", 1)[1])
    pins.append(p)

# --- AMD, Windows x64 (Phase 4e) ---------------------------------------------------------------
# AMD's own deployment package (a zip with the .nupkg name), 12 DLLs and the provider's config, never rehosted. The set is the one
# spike S-A4 proved loads and runs from an admin-only folder: no vitis-ai-runtime.dll, no dyn_bins.dll, no xclbins.
if want("amd"):
    p = Pin("amd_win_x64", "amd", "windows", "x86_64", "", "ryzenai", "1.9.0", "ryzenai")
    n = p.add_archive(archive("RyzenAI_Deployment.1.9.0.nupkg", "https://download.amd.com/opendownload/RyzenAI/1.9.0/RyzenAI_Deployment.1.9.0.nupkg", "zip"))
    N = "runtimes/win-x64/native/"
    for f in ("D3D12Core.dll", "DirectML.dll", "dyn_dispatch_core.dll", "onnxruntime-genai.dll", "onnxruntime.dll",
              "onnxruntime_providers_ryzenai.dll", "onnxruntime_providers_shared.dll", "onnxruntime_providers_vitisai.dll",
              "onnxruntime_vitisai_ep.dll", "onnxruntime_vitis_ai_custom_ops.dll", "ryzen_mm.dll", "z.dll", "vaip_config.json"):
        zip_file(p, n, N + f, "ryzenai/" + f)
    zip_file(p, n, "LICENSE.txt", "ryzenai/LICENSE-AMD.txt")
    pins.append(p)


def q_(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'

out = ["// SPDX-License-Identifier: GPL-3.0-or-later",
       "// Generated by tools/npu-runtime/make_pins.py from the vendors' archives. Do not edit by hand."]
for p in pins:
    out.append("")
    out.append("// %s: %d archives, %d files, %d links" % (p.ident, len(p.archives), len(p.files), len(p.links)))
    out.append("const ArchiveRow %s_archives[] = {" % p.ident)
    for a in p.archives:
        out.append("    {%s, %s, %s, %s, %dLL}," % (q_(a["name"]), q_(a["url"]), q_(a["fmt"]), q_(a["sha"]), a["size"]))
    out.append("};")
    out.append("const FileRow %s_files[] = {" % p.ident)
    for ai, member, install, sha, size in p.files:
        out.append("    {%d, %s, %s, %s, %dLL}," % (ai, q_(member), q_(install), q_(sha), size))
    out.append("};")
    out.append("const LinkRow %s_links[] = {" % p.ident)
    for name, target in p.links:
        out.append("    {%s, %s}," % (q_(name), q_(target)))
    if not p.links:
        out.append("    {nullptr, nullptr},")
    out.append("};")
out.append("")
out.append("const PinRow kPinRows[] = {")
for p in pins:
    out.append("    {%s, %s, %s, %s, %s, %s, %s, %s,\n     %s_archives, %d, %s_files, %d, %s_links, %d}," % (
        q_(p.vendor), q_(p.os), q_(p.arch), q_(p.distro), q_(p.rid), q_(p.version), q_(p.engine), q_(p.ident),
        p.ident, len(p.archives), p.ident, len(p.files), p.ident, len(p.links)))
out.append("};")
print("\n".join(out))
