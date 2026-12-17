#!/usr/bin/env python3
"""Host C++20 engine, sample program, and static wiring tests for xrpn (rpn.so)."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent

CPP_HARNESS = r'''
#include "src/dwm-plugins/xrpn_engine.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <sys/stat.h>

using namespace bananarchy;

static ProgramStep S(OpCode op, int arg = 0) {
  return ProgramStep{op, 0.0, "", arg};
}

static bool approx(double a, double b, double eps = 1e-9) {
  return std::fabs(a - b) <= eps * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

static void runBasicStackAndFormatTests() {
  XrpnEngine e;

  // Fill stack: 9 ENTER 8 ENTER 7 ENTER 6 -> T=9, Z=8, Y=7, X=6
  e.inputDigit(9);
  assert(e.executeOp(S(OpCode::ENTER), false) == ExecStatus::OK);
  e.inputDigit(8);
  assert(e.executeOp(S(OpCode::ENTER), false) == ExecStatus::OK);
  e.inputDigit(7);
  assert(e.executeOp(S(OpCode::ENTER), false) == ExecStatus::OK);
  e.inputDigit(6);
  assert(e.commitEntry());
  assert(approx(e.t, 9.0) && approx(e.z, 8.0) && approx(e.y, 7.0) && approx(e.x, 6.0));

  // Repeated binary drops must preserve T = 9
  assert(e.executeOp(S(OpCode::ADD), false) == ExecStatus::OK);
  assert(approx(e.x, 13.0) && approx(e.y, 8.0) && approx(e.z, 9.0) && approx(e.t, 9.0));
  assert(approx(e.lastX, 6.0));

  assert(e.executeOp(S(OpCode::ADD), false) == ExecStatus::OK);
  assert(approx(e.x, 21.0) && approx(e.y, 9.0) && approx(e.z, 9.0) && approx(e.t, 9.0));

  assert(e.executeOp(S(OpCode::MUL), false) == ExecStatus::OK);
  assert(approx(e.x, 189.0) && approx(e.y, 9.0) && approx(e.z, 9.0) && approx(e.t, 9.0));

  // ENTER and CLx stack-lift suppression
  assert(e.executeOp(S(OpCode::CLST), false) == ExecStatus::OK);
  e.inputDigit(5);
  assert(e.executeOp(S(OpCode::ENTER), false) == ExecStatus::OK);
  e.inputDigit(2);
  assert(e.executeOp(S(OpCode::CLX), false) == ExecStatus::OK);
  e.inputDigit(4);  // replaces X=0 without double-lifting
  assert(e.executeOp(S(OpCode::ADD), false) == ExecStatus::OK);
  assert(approx(e.x, 9.0) && approx(e.y, 0.0));

  // SWAP, RDN, RUP, LASTx
  e.x = 1.0; e.y = 2.0; e.z = 3.0; e.t = 4.0;
  e.executeOp(S(OpCode::SWAP), false);
  assert(approx(e.x, 2.0) && approx(e.y, 1.0) && approx(e.z, 3.0) && approx(e.t, 4.0));
  e.executeOp(S(OpCode::RDN), false);
  assert(approx(e.x, 1.0) && approx(e.y, 3.0) && approx(e.z, 4.0) && approx(e.t, 2.0));
  e.executeOp(S(OpCode::RUP), false);
  assert(approx(e.x, 2.0) && approx(e.y, 1.0) && approx(e.z, 3.0) && approx(e.t, 4.0));
  e.lastX = 42.0;
  e.stackLiftEnabled = true;
  e.executeOp(S(OpCode::LASTX), false);
  assert(approx(e.x, 42.0) && approx(e.y, 2.0));

  // Live digit, decimal, EEX, CHS, backspace
  e.clearAll();
  e.inputDigit(1);
  e.inputDecimal();
  e.inputDigit(5);
  e.inputEex();
  e.inputDigit(3);
  e.inputChs();  // toggles exponent sign -> 1.5e-3
  assert(e.commitEntry());
  assert(approx(e.x, 0.0015));

  e.clearAll();
  e.inputDigit(1);
  e.inputDigit(2);
  e.inputChs();
  e.backspace();
  assert(e.commitEntry());
  assert(approx(e.x, -1.0));
  e.backspace();  // non-entering backspace acts as CLx
  assert(approx(e.x, 0.0));
  assert(!e.stackLiftEnabled);

  // Formatting modes and -0 suppression
  assert(XrpnEngine::formatValue(-0.0, DisplayMode::FIX, 4) == "0.0000");
  assert(XrpnEngine::formatValue(-1e-9, DisplayMode::FIX, 2) == "0.00");
  assert(XrpnEngine::formatValue(12345.0, DisplayMode::ENG, 2) == "12.35e+03");
  assert(XrpnEngine::formatValue(0.0045, DisplayMode::ENG, 2) == "4.50e-03");
  assert(XrpnEngine::formatValue(123.4, DisplayMode::SCI, 2) == "1.23e+02");
  assert(XrpnEngine::formatValue(42.5, DisplayMode::NORM, 4) == "42.5");
}

static void runScientificAndErrorTests() {
  XrpnEngine e;

  // DEG / RAD / GRAD trig
  e.executeOp(S(OpCode::SET_DEG), false);
  e.x = 30.0;
  e.executeOp(S(OpCode::SIN), false);
  assert(approx(e.x, 0.5));
  e.executeOp(S(OpCode::ASIN), false);
  assert(approx(e.x, 30.0));
  e.x = 90.0;
  e.executeOp(S(OpCode::COS), false);
  assert(e.x == 0.0);

  e.executeOp(S(OpCode::SET_RAD), false);
  e.x = XrpnEngine::kPi / 6.0;
  e.executeOp(S(OpCode::SIN), false);
  assert(approx(e.x, 0.5));

  e.executeOp(S(OpCode::SET_GRAD), false);
  e.x = 100.0;
  e.executeOp(S(OpCode::SIN), false);
  assert(approx(e.x, 1.0));
  e.x = 50.0;
  e.executeOp(S(OpCode::TAN), false);
  assert(approx(e.x, 1.0));

  e.executeOp(S(OpCode::SET_DEG), false);

  // Hyperbolic
  e.x = 0.0;
  e.executeOp(S(OpCode::COSH), false);
  assert(approx(e.x, 1.0));
  e.executeOp(S(OpCode::ACOSH), false);
  assert(approx(e.x, 0.0));
  e.x = 1.0;
  e.executeOp(S(OpCode::SINH), false);
  e.executeOp(S(OpCode::ASINH), false);
  assert(approx(e.x, 1.0));
  e.x = 0.5;
  e.executeOp(S(OpCode::ATANH), false);
  e.executeOp(S(OpCode::TANH), false);
  assert(approx(e.x, 0.5));

  // Roots, powers, logs, odd negative root
  e.y = -8.0; e.x = 3.0;
  assert(e.executeOp(S(OpCode::XROOT), false) == ExecStatus::OK);
  assert(approx(e.x, -2.0));
  assert(e.executeOp(S(OpCode::CBRT), false) == ExecStatus::OK);
  e.x = -27.0;
  assert(e.executeOp(S(OpCode::CBRT), false) == ExecStatus::OK);
  assert(approx(e.x, -3.0));

  e.y = 2.0; e.x = 10.0;
  assert(e.executeOp(S(OpCode::POW), false) == ExecStatus::OK);
  assert(approx(e.x, 1024.0));
  assert(e.executeOp(S(OpCode::LOG2), false) == ExecStatus::OK);
  assert(approx(e.x, 10.0));
  assert(e.executeOp(S(OpCode::EXP2), false) == ExecStatus::OK);
  assert(approx(e.x, 1024.0));
  e.x = 1000.0;
  assert(e.executeOp(S(OpCode::LOG10), false) == ExecStatus::OK);
  assert(approx(e.x, 3.0));
  assert(e.executeOp(S(OpCode::EXP10), false) == ExecStatus::OK);
  assert(approx(e.x, 1000.0));

  // Constants, rounding, conversions, percentages
  e.executeOp(S(OpCode::PI_CONST), false);
  assert(approx(e.x, XrpnEngine::kPi));
  e.executeOp(S(OpCode::E_CONST), false);
  assert(approx(e.x, XrpnEngine::kEuler));
  assert(e.executeOp(S(OpCode::LN), false) == ExecStatus::OK);
  assert(approx(e.x, 1.0));
  assert(e.executeOp(S(OpCode::EXP), false) == ExecStatus::OK);
  assert(approx(e.x, XrpnEngine::kEuler));

  e.executeOp(S(OpCode::SET_FIX, 2), false);
  e.x = 3.14159;
  assert(e.executeOp(S(OpCode::ROUND), false) == ExecStatus::OK);
  assert(approx(e.x, 3.14));
  e.executeOp(S(OpCode::SET_NORM), false);

  e.executeOp(S(OpCode::RAND), false);
  assert(e.x >= 0.0 && e.x < 1.0);

  e.x = 180.0;
  e.executeOp(S(OpCode::TO_RAD), false);
  assert(approx(e.x, XrpnEngine::kPi));
  e.executeOp(S(OpCode::TO_DEG), false);
  assert(approx(e.x, 180.0));

  e.x = 1.5;
  e.executeOp(S(OpCode::TO_HMS), false);
  assert(approx(e.x, 1.3));
  e.executeOp(S(OpCode::TO_H), false);
  assert(approx(e.x, 1.5));

  e.y = 3.0; e.x = 4.0;
  e.executeOp(S(OpCode::TO_POLAR), false);
  assert(approx(e.x, 5.0));
  e.executeOp(S(OpCode::TO_RECT), false);
  assert(approx(e.x, 4.0) && approx(e.y, 3.0));

  e.y = 200.0; e.x = 15.0;
  e.executeOp(S(OpCode::PCT), false);
  assert(approx(e.x, 30.0) && approx(e.y, 200.0));
  e.x = 250.0; e.y = 200.0;
  e.executeOp(S(OpCode::DPCT), false);
  assert(approx(e.x, 25.0) && approx(e.y, 200.0));

  // Combinatorics & GCD/LCM/MOD
  e.x = 5.0;
  assert(e.executeOp(S(OpCode::FACT), false) == ExecStatus::OK);
  assert(approx(e.x, 120.0));
  e.y = 10.0; e.x = 3.0;
  assert(e.executeOp(S(OpCode::NCR), false) == ExecStatus::OK);
  assert(approx(e.x, 120.0));
  e.y = 10.0; e.x = 3.0;
  assert(e.executeOp(S(OpCode::NPR), false) == ExecStatus::OK);
  assert(approx(e.x, 720.0));
  e.y = 48.0; e.x = 18.0;
  assert(e.executeOp(S(OpCode::GCD), false) == ExecStatus::OK);
  assert(approx(e.x, 6.0));
  e.y = 12.0; e.x = 18.0;
  assert(e.executeOp(S(OpCode::LCM), false) == ExecStatus::OK);
  assert(approx(e.x, 36.0));
  e.y = -1.0; e.x = 3.0;
  assert(e.executeOp(S(OpCode::MOD), false) == ExecStatus::OK);
  assert(approx(e.x, 2.0));

  // Non-destructive domain/div-by-zero checks
  auto expectErrUnchanged = [&](OpCode op, double xv, double yv = 7.0) {
    e.x = xv; e.y = yv; e.z = 11.0; e.t = 13.0; e.lastX = 99.0;
    ExecStatus st = e.executeOp(S(op), false);
    assert(st == ExecStatus::ERR);
    assert(!e.lastError.empty());
    assert(approx(e.x, xv) && approx(e.y, yv) && approx(e.z, 11.0) &&
           approx(e.t, 13.0) && approx(e.lastX, 99.0));
  };
  expectErrUnchanged(OpCode::DIV, 0.0, 5.0);
  expectErrUnchanged(OpCode::INV, 0.0);
  expectErrUnchanged(OpCode::SQRT, -1.0);
  expectErrUnchanged(OpCode::LN, 0.0);
  expectErrUnchanged(OpCode::LOG10, -2.0);
  expectErrUnchanged(OpCode::ASIN, 1.5);
  expectErrUnchanged(OpCode::TAN, 90.0);
  expectErrUnchanged(OpCode::ACOSH, 0.5);
  expectErrUnchanged(OpCode::ATANH, 1.0);
  expectErrUnchanged(OpCode::FACT, -1.0);
}

static void runMemoryAndStatTests() {
  XrpnEngine e;
  for (int i = 0; i < 20; ++i) {
    e.x = 100.0 + i * 3.0;
    assert(e.executeOp(S(OpCode::STO, i), false) == ExecStatus::OK);
  }
  e.x = 10.0;
  assert(e.executeOp(S(OpCode::STO_ADD, 19), false) == ExecStatus::OK);
  assert(approx(e.mem[19], 167.0));
  e.x = 7.0;
  assert(e.executeOp(S(OpCode::STO_SUB, 19), false) == ExecStatus::OK);
  assert(approx(e.mem[19], 160.0));
  e.x = 2.0;
  assert(e.executeOp(S(OpCode::STO_MUL, 19), false) == ExecStatus::OK);
  assert(approx(e.mem[19], 320.0));
  e.x = 4.0;
  assert(e.executeOp(S(OpCode::STO_DIV, 19), false) == ExecStatus::OK);
  assert(approx(e.mem[19], 80.0));
  e.x = 0.0;
  assert(e.executeOp(S(OpCode::STO_DIV, 19), false) == ExecStatus::ERR);
  assert(approx(e.mem[19], 80.0));

  e.x = 5.0;
  assert(e.executeOp(S(OpCode::RCL_ADD, 19), false) == ExecStatus::OK);
  assert(approx(e.x, 85.0));
  assert(e.executeOp(S(OpCode::RCL_SUB, 19), false) == ExecStatus::OK);
  assert(approx(e.x, 5.0));
  assert(e.executeOp(S(OpCode::RCL_MUL, 19), false) == ExecStatus::OK);
  assert(approx(e.x, 400.0));
  assert(e.executeOp(S(OpCode::RCL_DIV, 19), false) == ExecStatus::OK);
  assert(approx(e.x, 5.0));

  // Stats points: (1, 3), (2, 5), (3, 7), (4, 9) -> y = 2x + 1
  const double xs[4] = {1, 2, 3, 4};
  const double ys[4] = {3, 5, 7, 9};
  for (int i = 0; i < 4; ++i) {
    e.y = ys[i];
    e.x = xs[i];
    assert(e.executeOp(S(OpCode::SIGMA_PLUS), false) == ExecStatus::OK);
    assert(approx(e.x, static_cast<double>(i + 1)));
  }
  // Stats accumulators must never clobber R00..R19
  assert(approx(e.mem[0], 100.0));
  assert(approx(e.mem[19], 80.0));

  assert(e.executeOp(S(OpCode::STAT_MEAN), false) == ExecStatus::OK);
  assert(approx(e.x, 2.5) && approx(e.y, 6.0));
  assert(e.executeOp(S(OpCode::STAT_SDEV), false) == ExecStatus::OK);
  assert(approx(e.x, std::sqrt(5.0 / 3.0)) && approx(e.y, std::sqrt(20.0 / 3.0)));
  assert(e.executeOp(S(OpCode::STAT_PSDEV), false) == ExecStatus::OK);
  assert(approx(e.x, std::sqrt(1.25)) && approx(e.y, std::sqrt(5.0)));
  assert(e.executeOp(S(OpCode::STAT_LR), false) == ExecStatus::OK);
  assert(approx(e.x, 1.0) && approx(e.y, 2.0));
  assert(e.executeOp(S(OpCode::STAT_R), false) == ExecStatus::OK);
  assert(approx(e.x, 1.0));
  e.x = 10.0;
  assert(e.executeOp(S(OpCode::STAT_YHAT), false) == ExecStatus::OK);
  assert(approx(e.x, 21.0));

  e.y = 9.0; e.x = 4.0;
  assert(e.executeOp(S(OpCode::SIGMA_MINUS), false) == ExecStatus::OK);
  assert(e.statN == 3);
  e.executeOp(S(OpCode::CLSIG), false);
  assert(e.statN == 0);
  e.executeOp(S(OpCode::CLREG), false);
  for (int i = 0; i < 20; ++i) assert(e.mem[i] == 0.0);
}

static void runProgramAndPersistenceTests(const std::string& tmpDir, const std::string& repoRoot) {
  XrpnEngine e;

  // 100-step capacity limit
  for (int i = 0; i < 100; ++i) {
    assert(e.insertProgramStep(i, S(OpCode::NOP)));
  }
  assert(!e.insertProgramStep(100, S(OpCode::NOP)));
  assert(e.program.size() == 100);

  // Oversized 101-step .rpn file must fail cleanly
  std::string tooBig = tmpDir + "/too_big.rpn";
  {
    std::ofstream f(tooBig);
    for (int i = 0; i < 101; ++i) f << "+\n";
  }
  assert(!e.loadProgramFile(tooBig));

  // Test all 12 conditional tests cleanly
  auto testCond = [&](OpCode condOp, double xv, double yv) -> bool {
    e.clearAll();
    e.x = xv; e.y = yv;
    e.insertProgramStep(0, S(condOp));
    e.insertProgramStep(1, S(OpCode::NUM) );
    e.program[1].numVal = 1.0; e.program[1].numText = "1";
    e.insertProgramStep(2, S(OpCode::RTN));
    assert(e.startProgramAt(0));
    assert(e.runSlice(100, 1000) == ExecStatus::HALT);
    return approx(e.x, 1.0);
  };
  assert(testCond(OpCode::TEST_X_EQ_0, 0.0, 1.0));
  assert(!testCond(OpCode::TEST_X_EQ_0, 2.0, 1.0));
  assert(testCond(OpCode::TEST_X_NE_0, 2.0, 1.0));
  assert(testCond(OpCode::TEST_X_LT_0, -1.0, 1.0));
  assert(testCond(OpCode::TEST_X_GT_0, 1.0, 1.0));
  assert(testCond(OpCode::TEST_X_LE_0, 0.0, 1.0));
  assert(testCond(OpCode::TEST_X_GE_0, 0.0, 1.0));
  assert(testCond(OpCode::TEST_X_EQ_Y, 5.0, 5.0));
  assert(testCond(OpCode::TEST_X_NE_Y, 5.0, 6.0));
  assert(testCond(OpCode::TEST_X_LT_Y, 4.0, 5.0));
  assert(testCond(OpCode::TEST_X_GT_Y, 6.0, 5.0));
  assert(testCond(OpCode::TEST_X_LE_Y, 5.0, 5.0));
  assert(testCond(OpCode::TEST_X_GE_Y, 5.0, 5.0));

  // Infinite GSB recursion hits subroutine call depth guard cleanly
  e.clearAll();
  e.insertProgramStep(0, S(OpCode::LBL, 0));
  e.insertProgramStep(1, S(OpCode::GSB, 0));
  assert(e.startProgramAt(0));
  assert(e.runSlice(1000, 100000) == ExecStatus::ERR);

  // Nested GSB + ISG loop summing 1..5
  std::string isgPath = tmpDir + "/isg_sum.rpn";
  {
    std::ofstream f(isgPath);
    f << "# Title: Sum 1..5\n"
      << "LBL 0\n"
      << "0\nSTO 01\n"
      << "1.00501\nSTO 00\n"
      << "LBL 1\n"
      << "RCL 00\nINT\nGSB 9\n"
      << "ISG 00\nGTO 1\n"
      << "RCL 01\nRTN\n"
      << "LBL 9\nSTO+ 01\nRTN\n";
  }
  assert(e.loadProgramFile(isgPath));
  assert(e.startProgramAt(0));
  assert(e.runSlice(1000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 15.0));

  // Save and reload .rpn round-trip
  std::string rtPath = tmpDir + "/roundtrip.rpn";
  e.programTitle = "Sum Test";
  assert(e.saveProgramFile(rtPath));
  XrpnEngine eRt;
  assert(eRt.loadProgramFile(rtPath));
  assert(eRt.programTitle == "Sum Test");
  assert(eRt.program.size() == e.program.size());

  // PAUSE / STOP / infinite-loop step cap
  e.clearAll();
  e.insertProgramStep(0, ProgramStep{OpCode::NUM, 7.0, "7", 0});
  e.insertProgramStep(1, S(OpCode::PAUSE));
  e.insertProgramStep(2, ProgramStep{OpCode::NUM, 9.0, "9", 0});
  e.insertProgramStep(3, S(OpCode::STOP));
  assert(e.startProgramAt(0));
  assert(e.runSlice(1000, 100000) == ExecStatus::PAUSE);
  assert(approx(e.x, 7.0));
  assert(e.runSlice(1000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 9.0));

  e.clearAll();
  e.insertProgramStep(0, S(OpCode::LBL, 0));
  e.insertProgramStep(1, S(OpCode::GTO, 0));
  assert(e.startProgramAt(0));
  assert(e.runSlice(4000, 10000) == ExecStatus::OK);
  assert(e.running);
  ExecStatus capSt = ExecStatus::OK;
  for (int k = 0; k < 5 && capSt == ExecStatus::OK; ++k) {
    capSt = e.runSlice(4000, 10000);
  }
  assert(capSt == ExecStatus::ERR);
  assert(!e.running);

  // state.tsv save/load + 0600 permissions
  std::string stPath = tmpDir + "/state.tsv";
  e.clearAll();
  e.x = 12.5; e.y = 25.0; e.z = 50.0; e.t = 75.0; e.lastX = 3.0;
  e.mem[0] = 42.25; e.mem[19] = -99.5;
  e.statN = 2; e.sumX = 3; e.sumX2 = 5; e.sumY = 7; e.sumY2 = 25; e.sumXY = 11;
  assert(e.saveStateFile(stPath));
  struct stat st {};
  assert(::stat(stPath.c_str(), &st) == 0);
  assert((st.st_mode & 0777) == 0600);

  XrpnEngine e2;
  assert(e2.loadStateFile(stPath));
  assert(approx(e2.x, 12.5) && approx(e2.t, 75.0) && approx(e2.mem[19], -99.5));
  assert(e2.statN == 2 && approx(e2.sumXY, 11.0));

  // Sample .rpn files under overlay/rootfs/usr/share/sxmo/xrpn/
  const std::string sampDir = repoRoot + "/overlay/rootfs/usr/share/sxmo/xrpn";

  // 1) quadratic.rpn: x^2 - 5x + 6 = 0 -> r1=3, r2=2
  assert(e.loadProgramFile(sampDir + "/quadratic.rpn"));
  assert(e.program.size() <= 40);
  e.z = 1.0; e.y = -5.0; e.x = 6.0;
  assert(e.startProgramAt(0));
  assert(e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 3.0) && approx(e.y, 2.0));
  e.z = 1.0; e.y = 0.0; e.x = 1.0;
  assert(e.startProgramAt(0));
  assert(e.runSlice(5000, 100000) == ExecStatus::ERR);

  // 2) haversine-km.rpn: Equator (0,0) -> (0,1) = 6371.0088 * pi / 180
  assert(e.loadProgramFile(sampDir + "/haversine-km.rpn"));
  assert(e.program.size() <= 40);
  e.t = 0.0; e.z = 0.0; e.y = 0.0; e.x = 1.0;
  assert(e.startProgramAt(0));
  assert(e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 6371.0088 * XrpnEngine::kPi / 180.0, 1e-6));
  e.t = 60.1699; e.z = 24.9384; e.y = 51.5074; e.x = -0.1278;
  assert(e.startProgramAt(0));
  assert(e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(e.x > 1815.0 && e.x < 1830.0);

  // 3) factorial-loop.rpn: 0! = 1, 5! = 120, 7! = 5040
  assert(e.loadProgramFile(sampDir + "/factorial-loop.rpn"));
  assert(e.program.size() <= 40);
  e.x = 0.0;
  assert(e.startProgramAt(0) && e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 1.0));
  e.x = 5.0;
  assert(e.startProgramAt(0) && e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 120.0));
  e.x = 7.0;
  assert(e.startProgramAt(0) && e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 5040.0));

  // 4) loan-payment.rpn: $100,000 @ 6% for 360 months -> ~599.550525; 0% -> P/n
  assert(e.loadProgramFile(sampDir + "/loan-payment.rpn"));
  assert(e.program.size() <= 40);
  e.z = 100000.0; e.y = 6.0; e.x = 360.0;
  assert(e.startProgramAt(0) && e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 599.550525152757, 1e-6));
  e.z = 12000.0; e.y = 0.0; e.x = 12.0;
  assert(e.startProgramAt(0) && e.runSlice(5000, 100000) == ExecStatus::HALT);
  assert(approx(e.x, 1000.0));
}

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  runBasicStackAndFormatTests();
  runScientificAndErrorTests();
  runMemoryAndStatTests();
  runProgramAndPersistenceTests(argv[1], argv[2]);
  std::printf("XRPN_CPP_HARNESS_OK\n");
  return 0;
}
'''


def fail(msg: str) -> int:
  print(f"[fail] {msg}", file=sys.stderr)
  return 1


def check_arm_elf(path: pathlib.Path, errors: list[str]) -> None:
  if not path.is_file():
    errors.append(f"missing ELF artifact: {path}")
    return
  hdr = path.read_bytes()[:4]
  if hdr != b"\x7fELF":
    errors.append(f"not an ELF binary: {path}")
    return
  res = subprocess.run(
      ["readelf", "-h", str(path)], capture_output=True, text=True, check=False
  )
  if res.returncode != 0 or "ARM" not in res.stdout:
    errors.append(f"not an ARM ELF binary: {path}")


def main() -> int:
  errors: list[str] = []

  with tempfile.TemporaryDirectory(prefix="bananarchy-xrpn-test-") as td:
    tmp = pathlib.Path(td)
    cpp_path = tmp / "test_xrpn.cpp"
    bin_path = tmp / "test_xrpn"
    cpp_path.write_text(CPP_HARNESS, encoding="utf-8")

    comp = subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{BASE}",
            str(cpp_path),
            "-lm",
            "-o",
            str(bin_path),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if comp.returncode != 0:
      return fail(f"C++ harness compile failed:\n{comp.stderr}")

    run = subprocess.run(
        [str(bin_path), str(tmp), str(BASE)],
        capture_output=True,
        text=True,
        check=False,
    )
    if run.returncode != 0 or "XRPN_CPP_HARNESS_OK" not in run.stdout:
      return fail(f"C++ harness failed:\n{run.stdout}\n{run.stderr}")

  # Security and theming static checks
  for rel in ("src/dwm-plugins/xrpn_engine.h", "src/dwm-plugins/rpn_plugin.cpp"):
    txt = (BASE / rel).read_text(encoding="utf-8")
    if "std::system" in txt or "system(" in txt or "popen(" in txt:
      errors.append(f"forbidden shell invocation in {rel}")
  rpn_cpp = (BASE / "src/dwm-plugins/rpn_plugin.cpp").read_text(encoding="utf-8")
  if re.search(r"\b0x[0-9a-fA-F]{6}\b", rpn_cpp):
    errors.append("hardcoded 24-bit RGB literal found in rpn_plugin.cpp")
  if "--preload" not in rpn_cpp or "isPreload" not in rpn_cpp:
    errors.append("rpn_plugin.cpp missing --preload 0 MB idle guard")
  if "cycleMainTab" not in rpn_cpp or "[Call]Tab" not in rpn_cpp:
    errors.append("rpn_plugin.cpp missing 1-step tab switching bindings")
  if rpn_cpp.count("neoui_draw_tabs(") != 1:
    errors.append("rpn_plugin.cpp should call neoui_draw_tabs() only for the main tab strip")

  # Artifact & symlink checks
  for rel in (
      "prebuilt/sxmo-x11/usr/lib/dwm/plugins/rpn.so",
      "overlay/rootfs/usr/lib/dwm/plugins/rpn.so",
  ):
    check_arm_elf(BASE / rel, errors)

  for rel in (
      "prebuilt/sxmo-x11/usr/bin/xrpn",
      "prebuilt/sxmo-x11/usr/bin/rpn",
      "overlay/rootfs/usr/bin/xrpn",
      "overlay/rootfs/usr/bin/rpn",
  ):
    p = BASE / rel
    if not p.is_symlink() or os.readlink(p) != "dwm-plugin":
      errors.append(f"missing or invalid dwm-plugin symlink: {rel}")

  # Desktop / plugin wiring checks
  wiring_checks = [
      ("src/dwm-plugins/files_plugin.cpp", ["isRpnExt", "actId == 31", "xrpn"]),
      ("src/dwm-plugins/dwm_plugin_runner.c", ['"xrpn"', '"rpn"']),
      ("src/dwm-plugins/phone_data.h", ["kIconCalc", '"xrpn.pid"', '"rpn"']),
      ("src/neoui/neoui.cpp", ['"rpn"']),
      ("src/xdrawer/xdrawer.cpp", ['"xrpn.pid"', "dwm_plugin_rpn.fifo"]),
      ("src/sxmo-dmenu/dmenu.c", ["ICON_CLC", "@plugin:rpn", '"xrpn.pid"']),
      ("overlay/rootfs/usr/bin/bananarchy-duress-activate", [" rpn "]),
      ("overlay/rootfs/usr/bin/sxmo_killwindow.sh", ["xrpn.pid:/tmp/dwm_plugin_rpn.fifo"]),
      ("overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_apps.sh", ["write_line_app xrpn"]),
      ("overlay/rootfs/usr/bin/sxmo_appmenu.sh", ["Calculator", "^0^xrpn"]),
      ("overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_contextmenu.sh", ["Calculator", "^ 0 ^ xrpn"]),
  ]
  for rel, needles in wiring_checks:
    txt = (BASE / rel).read_text(encoding="utf-8")
    for n in needles:
      if n not in txt:
        errors.append(f"{rel} missing wiring token: {n}")

  for sample in ("quadratic.rpn", "haversine-km.rpn", "factorial-loop.rpn", "loan-payment.rpn"):
    sp = BASE / "overlay/rootfs/usr/share/sxmo/xrpn" / sample
    if not sp.is_file():
      errors.append(f"missing sample program: {sp}")

  if errors:
    for err in errors:
      print(f"[fail] {err}", file=sys.stderr)
    return 1

  print("[ok] test-xrpn.py: engine, stack T-persistence, 20 regs, stats, 100-step VM, samples, ELFs, and wiring passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
