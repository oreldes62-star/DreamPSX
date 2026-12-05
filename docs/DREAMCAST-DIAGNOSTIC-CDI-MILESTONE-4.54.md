# First bootable Dreamcast diagnostic CDI — milestone 4.54

## Goal

Produce a self-booting Dreamcast disc image from the existing KallistiOS diagnostic application, so the project has a real Dreamcast executable packaged in a CDI rather than only a host test suite and a cross-compiled ELF.

## Build pipeline

The GitHub Actions workflow `.github/workflows/dreamcast-kos-audio.yml` now:

1. Builds the pinned KallistiOS SDK with the SH-4 toolchain.
2. Compiles all 23 DreamPSX core/platform translation units into `libdreampsx_core.a`.
3. Links the diagnostic application as `dreampsx-audio-smoke.elf`.
4. Verifies the executable header and archive member count.
5. Builds `mkdcdisc` and packages a compact self-booting CDI with `mkdcdisc -e ... -N -o ...`.
6. Uploads the ELF, static archive, and CDI as the `dreampsx-dreamcast-build` artifact.

Successful build:
https://github.com/oreldes62-star/DreamPSX/actions/runs/46770072759

Artifact:
https://github.com/oreldes62-star/DreamPSX/actions/runs/46770072759/artifacts/15550958529

## What the diagnostic CDI does

The diagnostic application initializes the PS1 machine core, executes R3000A instruction and machine-loop checks, exercises RAM bus access, GPU MMIO, VRAM upload/readback, GPU DMA, triangle rasterization, textured rendering and semi-transparency paths, then starts the 44.1 kHz stereo AICA diagnostic tone.

It is a bootable Dreamcast diagnostic, not yet a playable PS1 emulator frontend. The frontend can load a user-supplied 512 KiB `PSXBIOS.BIN` from the Dreamcast disc root and execute from the PS1 reset vector. It can also mount `GAME.CUE` plus the referenced root-level BIN as a file-backed random-access `PsxDiscImage`, leaving the full image on the GD-ROM and reading sectors on demand. The current reader is single-file/single-track and does not yet validate a complete BIOS-to-game boot. Controller input is wired to the PS1 SIO0 digital-pad state, but a finished game-launching interface is not present.

## Validation scope

- The KallistiOS SH-4 cross-build completed successfully.
- The diagnostic ELF was verified as a SuperH executable.
- The CDI packaging and artifact upload steps completed successfully.
- The latest host CI run on commit `8da7ca3447c9f7f11030037ce44aa5b3ebdcdd47` passed all 50 tests:
  https://github.com/oreldes62-star/DreamPSX/actions/runs/46770314289

The CDI has not yet been launched in Flycast or on a physical Dreamcast. Successful packaging is not proof of runtime boot, video output, audio quality, performance, or game compatibility.

## Next steps

1. Download the CDI artifact and launch it in Flycast; confirm that the KallistiOS application boots, diagnostics run, and the AICA tone is audible.
2. Fix any runtime-specific startup or audio issues.
3. Validate BIOS CD-ROM commands and sector reads against a small homebrew disc using the new file-backed CUE/BIN mount.
4. Complete BIOS-to-game boot and handle the executable's CD-ROM filesystem and startup expectations.
5. Validate XA/CDDA audio and game video/input pacing in Flycast before attempting commercial titles.
