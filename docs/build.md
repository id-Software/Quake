## Build details

The native target requires 32-bit SPARC Solaris. Development and hardware
testing use Solaris 2.6 and the [tgcware](https://jupiterrise.com/tgcware/)
GNU utilities. The current target is the single-SM61 SPARCstation 10
described in the [README](../README.md). Since 3 December 2026 the test
machine has a second SM61 fitted, for the two-processor measurements in
[test.md](test.md); the project's envisaged larger system has two SM61
processors and 128 MB RAM.

Run all `Makefile.XGL` and `Makefile.Solaris` commands in this document from
`WinQuake/`.

The optional dispatcher `make -f Makefile.Solaris xglquake` runs the same
build. Existing software, XIL and OpenGL recipes are independent. Relative to
the repository root, XGL objects are kept in `WinQuake/build/xgl` and the
executable is `WinQuake/xglquake`. All engine objects in this target are
compiled with `XGLQUAKE`, never `GLQUAKE`.

Run the same make command after updating sources; no `clean` is needed for
normal source or header changes. GCC writes a `.d` file beside each object
to track the headers that source actually includes. Objects from older
builds without `.d` files rebuild once to establish these dependencies.
Changes to `Makefile.XGL` rebuild the XGL objects, including when upgrading
to the POSIX-threaded build. After overriding compiler options on the
command line, run `make -f Makefile.XGL clean` before rebuilding because the
dependency files only track inputs on disk. `clean` also removes the
generated dependency files.

Two things rebuild every object: a change to `Makefile.XGL`, and a change to
`xgl_local.h`, which every source includes through `quakedef.h`. That header
holds only what the original Quake sources need. The renderer's own
interface is in `xgl_render.h`, which only the `xgl_` sources include, so
renderer work normally rebuilds those alone.

The SDK paths default to `/opt/SUNWits/Graphics-sw/xgl` and `/usr/openwin`.
Override them if necessary:

```sh
make -f Makefile.XGL XGLHOME=/path/to/xgl OPENWINHOME=/path/to/openwin
```

The target uses the native compiler's 32-bit SPARC default. Use a compiler
configured for that ABI; a 64-bit build is not supported by the original
engine or the XGL renderer. The build enables `-ffast-math`, matching the
original Solaris release recipe, and omits `-ansi`. `CC`, `CPPFLAGS`, `CFLAGS`,
`LANGFLAGS`, `WARNFLAGS`, `LDFLAGS` and `XGL_LIBS` can be overridden on the
command line.

When updating from a build without `-ffast-math`, run
`make -f Makefile.XGL clean` once before rebuilding so every object uses the
new flags. Host regression tests also enable `-ffast-math` by default.


### Version

XGLQuake has its own version in `WinQuake/xgl_version.h`, starting at
0.1.0. The console shows it after the WinQuake version, as
`1.09 (XGLQuake 0.1.0)`, and the startup line that reports the window
carries it too. The last part goes up by one before every push to the
repository; after 99 it returns to 0 and the middle part goes up, so 0.1.99
is followed by 0.2.0.
