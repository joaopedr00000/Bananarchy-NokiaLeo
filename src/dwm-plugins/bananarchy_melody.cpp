// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy Monophonic Ringtone CLI Synthesizer & Player (bananarchy-melody)
// Supports Nokia RTTTL (.nrt, .rtttl, .rtx), Ericsson eMelody (.emy), and
// IrDA iMelody (.imy).

#include "monotone.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

volatile sig_atomic_t gStopRequested = 0;
pid_t gChildPid = -1;

void handleSignal(int) {
  gStopRequested = 1;
  if (gChildPid > 0) {
    ::kill(gChildPid, SIGTERM);
  }
}

void printUsage(const char* prog) {
  std::fprintf(stderr,
    "Usage:\n"
    "  %s --wav <input.{nrt,rtttl,rtx,emy,imy}> <output.wav> [--loops N]\n"
    "  %s --info <input.{nrt,rtttl,rtx,emy,imy}>\n"
    "  %s [--play] <input.{nrt,rtttl,rtx,emy,imy}> [--loops N] [--volume PCT]\n",
    prog, prog, prog);
}

}  // namespace

int main(int argc, char** argv) {
  using namespace bananarchy;

  if (argc < 2) {
    printUsage(argv[0]);
    return 1;
  }

  enum class Mode {
    Play = 0,
    Wav = 1,
    Info = 2,
  };

  Mode mode = Mode::Play;
  std::string inputPath;
  std::string outputWavPath;
  int loops = 1;
  int volumePct = 100;

  for (int i = 1; i < argc; ++i) {
    const char* arg = argv[i];
    if (!arg) continue;
    if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
      printUsage(argv[0]);
      return 0;
    } else if (std::strcmp(arg, "--wav") == 0) {
      mode = Mode::Wav;
    } else if (std::strcmp(arg, "--info") == 0) {
      mode = Mode::Info;
    } else if (std::strcmp(arg, "--play") == 0) {
      mode = Mode::Play;
    } else if (std::strcmp(arg, "--loops") == 0 && i + 1 < argc) {
      loops = std::clamp(std::atoi(argv[++i]), 1, 100);
    } else if (std::strncmp(arg, "--loops=", 8) == 0) {
      loops = std::clamp(std::atoi(arg + 8), 1, 100);
    } else if (std::strcmp(arg, "--volume") == 0 && i + 1 < argc) {
      volumePct = std::clamp(std::atoi(argv[++i]), 0, 150);
    } else if (std::strncmp(arg, "--volume=", 9) == 0) {
      volumePct = std::clamp(std::atoi(arg + 9), 0, 150);
    } else if (arg[0] != '-') {
      if (inputPath.empty()) {
        inputPath = arg;
      } else if (outputWavPath.empty()) {
        outputWavPath = arg;
      }
    }
  }

  if (inputPath.empty()) {
    printUsage(argv[0]);
    return 1;
  }

  MonotoneSong song;
  if (!parseMonotoneFile(inputPath, &song)) {
    std::fprintf(stderr, "bananarchy-melody: failed to parse '%s'\n",
                 inputPath.c_str());
    return 2;
  }

  if (mode == Mode::Info) {
    std::printf("NAME=%s\n", song.name.c_str());
    std::printf("COMPOSER=%s\n", song.composer.c_str());
    std::printf("FORMAT=%s\n", song.formatTag.c_str());
    std::printf("FORMAT_LABEL=%s\n", monotoneFormatLabel(song.format));
    std::printf("STYLE=%s\n", monotoneStyleLabel(song.style));
    std::printf("BPM=%d\n", song.bpm);
    std::printf("NOTES=%zu\n", song.notes.size());
    std::printf("PITCHED_NOTES=%d\n", song.pitchedNoteCount);
    std::printf("DURATION_MS=%d\n", song.totalDurationMs);
    return 0;
  }

  if (mode == Mode::Wav) {
    if (outputWavPath.empty()) {
      std::fprintf(stderr, "bananarchy-melody: --wav requires output path\n");
      return 1;
    }
    if (!synthesizeMonotoneWav(song, outputWavPath, loops)) {
      std::fprintf(stderr, "bananarchy-melody: failed to write WAV '%s'\n",
                   outputWavPath.c_str());
      return 3;
    }
    return 0;
  }

  // Play mode: synthesize single cycle to temp WAV and play with pw-play or mpv
  char tmpWav[128];
  std::snprintf(tmpWav, sizeof(tmpWav), "/tmp/bananarchy_melody_%d.wav",
                static_cast<int>(::getpid()));
  if (!synthesizeMonotoneWav(song, tmpWav, 1)) {
    std::fprintf(stderr, "bananarchy-melody: failed to synthesize '%s'\n",
                 inputPath.c_str());
    return 3;
  }

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  std::string runtimeDir = "/run/user/" + std::to_string(::getuid());
  const char* xdg = std::getenv("XDG_RUNTIME_DIR");
  struct stat stRuntime {};
  if (!xdg || !*xdg || ::stat(xdg, &stRuntime) != 0) {
    ::setenv("XDG_RUNTIME_DIR", runtimeDir.c_str(), 1);
  }

  bool playedWithPw = false;
  if (::access("/usr/bin/pw-play", X_OK) == 0) {
    char volBuf[32];
    std::snprintf(volBuf, sizeof(volBuf), "--volume=%.2f",
                  std::clamp(volumePct, 0, 150) / 100.0);
    for (int i = 0; i < loops && !gStopRequested; ++i) {
      pid_t pid = ::fork();
      if (pid == 0) {
        int devNull = ::open("/dev/null", O_RDWR);
        if (devNull >= 0) {
          ::dup2(devNull, STDIN_FILENO);
          ::dup2(devNull, STDOUT_FILENO);
          ::dup2(devNull, STDERR_FILENO);
          if (devNull > 2) ::close(devNull);
        }
        ::execl("/usr/bin/pw-play", "pw-play", volBuf, tmpWav,
                static_cast<char*>(nullptr));
        ::_exit(127);
      } else if (pid > 0) {
        gChildPid = pid;
        int st = 0;
        ::waitpid(pid, &st, 0);
        gChildPid = -1;
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
          playedWithPw = true;
        } else {
          break;
        }
        if (i + 1 < loops && !gStopRequested) {
          ::usleep(180000);
        }
      }
    }
  }

  if (!playedWithPw && !gStopRequested) {
    std::string volArg = "--volume=" + std::to_string(volumePct);
    std::string loopArg = "--loop=" + std::to_string(loops);
    pid_t pid = ::fork();
    if (pid == 0) {
      int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDIN_FILENO);
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        if (devNull > 2) ::close(devNull);
      }
      ::execlp("mpv", "mpv", "--no-config", "--no-terminal",
               "--no-resume-playback", "--quiet", "--vo=null", "--no-video",
               "--ao=pipewire,pulse,alsa", "--audio-channels=stereo",
               "--audio-samplerate=48000", "--volume-max=150", volArg.c_str(),
               loopArg.c_str(), tmpWav, static_cast<char*>(nullptr));
      ::_exit(127);
    } else if (pid > 0) {
      gChildPid = pid;
      int st = 0;
      ::waitpid(pid, &st, 0);
      gChildPid = -1;
    }
  }

  ::unlink(tmpWav);
  return 0;
}
