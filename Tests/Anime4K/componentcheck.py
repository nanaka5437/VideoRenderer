"""Compare the renderer's Anime4K with the original shaders, which run unchanged in OpenGL.

python componentcheck.py component.exe Anime4K-folder [picture.png]

Needs numpy, and av for a picture. See convert.py for the folder.
"""
import ctypes as C
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import numpy as np

NETWORKS = ("Restore/Anime4K_Restore_CNN_M.glsl", "Restore/Anime4K_Restore_CNN_Soft_M.glsl",
            "Upscale/Anime4K_Upscale_CNN_x2_M.glsl", "Upscale+Denoise/Anime4K_Upscale_Denoise_CNN_x2_M.glsl")
CLAMP = "Restore/Anime4K_Clamp_Highlights.glsl"


class GL:
    """Runs mpv user shaders as mpv does: RGBA16F textures, linear filter, clamped to the edge."""

    def __init__(self):
        user, gdi, self.gl = C.WinDLL("user32"), C.WinDLL("gdi32"), C.WinDLL("opengl32")
        user.CreateWindowExW.restype = user.GetDC.restype = self.gl.wglCreateContext.restype = C.c_void_p
        self.gl.wglGetProcAddress.restype = C.c_void_p
        window = user.CreateWindowExW(0, "STATIC", "gl", 0, 0, 0, 8, 8, None, None, None, None)
        dc = C.c_void_p(user.GetDC(C.c_void_p(window)))
        pfd = (C.c_ubyte * 40)(40, 0, 1, 0, 0x24, 0, 0, 0, 0, 32)
        assert gdi.SetPixelFormat(dc, gdi.ChoosePixelFormat(dc, pfd), pfd)
        assert self.gl.wglMakeCurrent(dc, C.c_void_p(self.gl.wglCreateContext(dc)))
        self.gl.glGetString.restype = C.c_char_p
        self.version = self.gl.glGetString(0x1F02).decode()

    def __getattr__(self, name):
        address = self.gl.wglGetProcAddress(name.encode())

        def call(*args):
            kinds = [C.c_float if isinstance(a, float) else C.c_int if isinstance(a, int) else C.c_void_p for a in args]
            function = C.WINFUNCTYPE(C.c_int, *kinds)(address or C.cast(getattr(self.gl, name), C.c_void_p).value)
            return function(*[C.cast(a, C.c_void_p) if k is C.c_void_p else a for a, k in zip(args, kinds)])
        setattr(self, name, call)
        return call

    def texture(self, w, h, data=None):
        name = C.c_uint()
        self.glGenTextures(1, C.pointer(name))
        self.glBindTexture(0x0DE1, name.value)
        for key, value in ((0x2801, 0x2601), (0x2800, 0x2601), (0x2802, 0x812F), (0x2803, 0x812F)):
            self.glTexParameteri(0x0DE1, key, value)
        pointer = None if data is None else data.ctypes.data_as(C.c_void_p)
        self.glTexImage2D(0x0DE1, 0, 0x881A, w, h, 0, 0x1908, 0x1406, pointer)
        return name.value, w, h

    def program(self, fragment):
        vertex = "#version 430\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }"
        program = self.glCreateProgram()
        for kind, text in ((0x8B31, vertex), (0x8B30, fragment)):
            shader = self.glCreateShader(kind)
            source = C.c_char_p(text.encode())
            self.glShaderSource(shader, 1, C.pointer(source), None)
            self.glCompileShader(shader)
            self.glAttachShader(program, shader)
        self.glLinkProgram(program)
        status = (C.c_int * 1)()
        self.glGetProgramiv(program, 0x8B82, status)
        if not status[0]:
            log = (C.c_char * 4000)()
            self.glGetProgramInfoLog(program, 4000, None, log)
            sys.exit(log.value.decode())
        return program

    def run(self, path, textures, part=slice(None)):
        """Runs the passes of a file. textures has at least MAIN, and gets all results."""
        for text in path.read_text(encoding="utf-8").split("//!DESC ")[1:][part]:
            hook = dict(re.findall(r"//!(HOOK|SAVE|WIDTH|HEIGHT) (.*)", text))
            binds = [name.strip() for name in re.findall(r"//!BIND (.*)", text)]
            size = []
            for key, default in (("WIDTH", "MAIN.w"), ("HEIGHT", "MAIN.h")):
                stack = []
                for token in hook.get(key, default).split():
                    if token == "*":
                        stack.append(stack.pop() * stack.pop())
                    elif "." in token:
                        name, side = token.split(".")
                        stack.append(textures[name][1 if side == "w" else 2])
                    else:
                        stack.append(int(token))
                size += stack
            w, h = size
            head = f"#version 430\nout vec4 color;\nconst vec2 target = vec2({w}, {h});\n"
            for i, name in enumerate(binds):
                _, tw, th = textures["MAIN" if name == "HOOKED" else name]
                for alias in {name, "MAIN" if name == "HOOKED" else name}:
                    head += (f"layout(binding = {i}) uniform sampler2D {alias}_raw;\n" if alias == name else f"#define {alias}_raw {name}_raw\n")
                    head += (f"#define {alias}_pos (gl_FragCoord.xy / target)\n#define {alias}_size vec2({tw}, {th})\n#define {alias}_pt (1 / {alias}_size)\n"
                             f"#define {alias}_tex(pos) texture({alias}_raw, pos)\n#define {alias}_texOff(off) texture({alias}_raw, {alias}_pos + {alias}_pt * vec2(off))\n")
            program = self.program(head + text.split("\n", 1)[1] + "\nvoid main() { color = hook(); }\n")
            result = self.texture(w, h)
            frame = C.c_uint()
            self.glGenFramebuffers(1, C.pointer(frame))
            self.glBindFramebuffer(0x8D40, frame.value)
            self.glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, result[0], 0)
            assert self.glCheckFramebufferStatus(0x8D40) == 0x8CD5
            self.glViewport(0, 0, w, h)
            self.glUseProgram(program)
            for i, name in enumerate(binds):
                self.glActiveTexture(0x84C0 + i)
                self.glBindTexture(0x0DE1, textures["MAIN" if name == "HOOKED" else name][0])
            self.glDrawArrays(4, 0, 3)
            assert self.glGetError() == 0
            textures[hook.get("SAVE", "MAIN").strip()] = result

    def read(self, texture):
        name, w, h = texture
        data = np.empty((h, w, 4), np.float32)
        self.glBindTexture(0x0DE1, name)
        self.glGetTexImage(0x0DE1, 0, 0x1908, 0x1406, data.ctypes.data_as(C.c_void_p))
        return data[..., :3]


def drawing(w, h):
    """Flat areas with dark lines, a little blurred, and some noise at the bottom."""
    rng = np.random.default_rng(1)
    y, x = np.mgrid[0:h * 4, 0:w * 4] / 4
    image = np.full((h * 4, w * 4, 3), 0.8)
    for _ in range(25):
        cx, cy, rx, ry = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(4, w / 4), rng.uniform(4, h / 4)
        distance = (np.hypot((x - cx) / rx, (y - cy) / ry) - 1) * min(rx, ry)
        image[distance < 0] = rng.uniform(0, 1, 3)
        image[abs(distance) < rng.uniform(0.4, 1.5)] = rng.uniform(0, 0.2, 3)
    image = image.reshape(h, 4, w, 4, 3).mean((1, 3))
    image = (image + np.roll(image, 1, 0) + np.roll(image, 1, 1)) / 3
    image[h * 3 // 4:] += rng.normal(0, 0.03, image[h * 3 // 4:].shape)
    return np.rint(image.clip(0, 1) * 255).astype(np.uint8)


def component(exe, networks, rgb):
    h, w = rgb.shape[:2]
    with tempfile.TemporaryDirectory() as folder:
        source, target = Path(folder, "in"), Path(folder, "out")
        np.dstack((rgb[..., ::-1], np.full((h, w), 255, np.uint8))).tofile(source)
        subprocess.run([exe, networks, str(w), str(h), source, target], check=True, env=os.environ | {"D3D_DEBUG": "1"})
        scale = 2 ** sum(network in "23" for network in networks)
        return np.fromfile(target, np.float16).reshape(h * scale, w * scale, 4)[..., :3].astype(np.float32)


def main():
    exe, root = str(Path(sys.argv[1]).resolve()), Path(sys.argv[2]) / "glsl"
    gl = GL()
    print("OpenGL", gl.version)
    pictures = {"drawing 322x182": drawing(322, 182), "drawing 67x45": drawing(67, 45),
                "noise 130x74": np.random.default_rng(2).integers(0, 256, (74, 130, 3), np.uint8)}
    if len(sys.argv) > 3:
        import av
        pictures["picture"] = next(av.open(sys.argv[3]).decode(video=0)).to_ndarray(format="rgb24")
    good = True
    print("steps of 8 bits: mean and highest difference, highest change by the networks")
    for title, rgb in pictures.items():
        h, w = rgb.shape[:2]
        source = np.dstack((rgb / 255, np.ones((h, w)))).astype(np.float32)
        # With x4 the renderer interpolates the highest luma twice instead of once, so only the pictures without limit are the same.
        for name, networks, limit in (("Restore", "0x", 0.5), ("Restore Soft", "1x", 0.5), ("mode A", "02", 1), ("mode B", "12", 1), ("mode C", "3", 0.5),
                                      ("A x4, no limit", "022x", 1), ("B x4, no limit", "122x", 1), ("C x4, no limit", "32x", 1),
                                      ("mode A, x4", "022", None), ("mode B, x4", "122", None), ("mode C, x4", "32", None)):
            textures = {"MAIN": gl.texture(w, h, source)}
            gl.run(root / CLAMP, textures, slice(0, 2))
            for network in networks.strip("x"):
                gl.run(root / NETWORKS[int(network)], textures)
            if networks[-1] != "x":
                gl.run(root / CLAMP, textures, slice(2, 3))
            expected = gl.read(textures["MAIN"])
            scale = expected.shape[0] // h
            change = abs(expected - source[..., :3].repeat(scale, 0).repeat(scale, 1)).max() * 255
            difference = abs(component(exe, networks, rgb) - expected) * 255
            ok = difference.max() < limit if limit else difference.mean() < 0.2
            good &= ok
            print(f"{title:16} {name:14} {difference.mean():.4f} {difference.max():6.3f} {change:4.0f} {'ok' if ok else 'FAILED'}")
    sys.exit(not good)


main()
