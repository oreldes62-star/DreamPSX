# First bootable Dreamcast diagnostic CDI — milestone 4.54

## Goal

Produce a self-booting Dreamcast disc image from the existing KallistiOS diagnostic application, so the project has a real Dreamcast executable packaged in a CDI rather than only a host test suite and a cross-compiled ELF.

## Build pipeline

The GitHub Actions workflow `.github/workflows/dreamcast-kos-audio.yml` now:

1. Builds the pinned KallistiOS SDK with the SH-4 toolchain.
2. Compiles all 23 DreamPSX core/platform translation units into `libdreampsx_core.a`.
3. Links the diagnostic application as `dreampsx-audio-smoke.elf`.
4. Verifies the executable header and archive member count.
5. Generates the redistributable PS-X EXE smoke disc with `tools/create_homebrew_disc.py`.
6. Builds `mkdcdisc` and packages the ELF plus the smoke disc's root-level files using `mkdcdisc -e ... -D ... -N -o ...`.
7. Uploads the ELF, static archive, and CDI as the `dreampsx-dreamcast-build` artifact.

Latest homebrew CDI build (commit `e446e8b`):
https://github.com/oreldes62-star/DreamPSX/actions/runs/47582458220

## What the diagnostic CDI does

The diagnostic application initializes the PS1 machine core, executes R3000A instruction and machine-loop checks, exercises RAM bus access, GPU MMIO, VRAM upload/readback, GPU DMA, triangle rasterization, textured rendering and semi-transparency paths, then starts the 44.1 kHz stereo AICA diagnostic tone.

It is a bootable Dreamcast diagnostic, not yet a playable PS1 emulator frontend. The CDI now packages a tiny redistributable PS-X EXE homebrew disc as `GAME.CUE` and `GAME.BIN`. Without a user BIOS, the frontend loads `SYSTEM.CNF`, reads the PS-X EXE through the file-backed random-access reader, initializes the PS1 CPU entry/GP/SP, and runs a small program that draws a red 80x80 square through GP0. With a user-supplied 512 KiB `PSXBIOS.BIN`, it instead starts at the BIOS reset vector and mounts the CUE/BIN for BIOS CD-ROM commands. The BIN remains on the GD-ROM; only requested sectors are read into the core's bounded buffers. Controller input is wired to the PS1 SIO0 digital-pad state, but a finished game-launching interface is not present.

## Validation scope

- The KallistiOS SH-4 cross-build completed successfully, including the BIOS-less homebrew boot path.
- The diagnostic ELF was verified as a SuperH executable.
- The workflow generated the small PS-X EXE ISO/CUE/BIN payload, added its directory contents to the self-booting CDI, and uploaded the artifact.
- Host CI passed 54/54 tests. The generated `GAME.CUE`/`GAME.BIN` payload is now booted through the real file-backed machine reader; the PS-X EXE runs and the test verifies the red GP0 square in VRAM. CD-ROM ReadN file-backed coverage also passes.
- Latest validated build and CDI artifact (commit `e446e8b`):
  https://github.com/oreldes62-star/DreamPSX/actions/runs/47582458220

The host regression run including generated homebrew boot passed all 54 tests:
  https://github.com/oreldes62-star/DreamPSX/actions/runs/47583109433

The CDI has not yet been launched in Flycast or on a physical Dreamcast. Successful packaging is not proof of runtime boot, video output, audio quality, performance, or game compatibility.

## Next steps

1. Download the CDI artifact from the latest build run and launch it in Flycast; confirm that the KallistiOS application boots, diagnostics run, the red-square PS1 homebrew program appears, and the AICA tone is audible.
2. Fix any runtime-specific startup, video, input or audio issues.
3. Validate BIOS CD-ROM commands and sector reads against a user-supplied BIOS and homebrew disc.
4. Complete BIOS-to-game boot and handle the executable's CD-ROM filesystem and startup expectations, then validate XA audio and controller/video pacing.
