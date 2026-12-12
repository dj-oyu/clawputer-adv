// -*- mode: Bluespec; -*-
// clawputer.qnt のシナリオテスト。
//   npx @informalsystems/quint test spec/clawputer_test.qnt
module clawputer_test {
  import clawputer.* from "./clawputer"

  run expressiveQuietRoundtripTest =
    init
      .then(all { assert(bgModeOf(w) == BgExpressive), assert(avatarPoseOf(w) == AvFull), w' = fOpenEpub(w) })
      .then(all { assert(bgModeOf(w) == BgQuiet), assert(avatarPoseOf(w) == AvPeek), w' = fGoBack(w) })
      .then(all { assert(bgModeOf(w) == BgExpressive), assert(avatarPoseOf(w) == AvFull), assert(safety), w' = w })

  run settingTwoModeCommitAndCancelTest =
    init
      .then(all { assert(canBeginSettingEdit(w, EdPicking)), w' = fBeginSettingEdit(w, EdPicking) })
      .then(all { w' = fPreviewSetting(w, 50) })
      .then(all { assert(w.previewValue == 50), assert(w.savedValue == 100), w' = fCancelSetting(w) })
      .then(all { assert(w.settingEdit == EdNone), assert(w.previewValue == 100), assert(w.savedValue == 100), w' = fBeginSettingEdit(w, EdPicking) })
      .then(all { w' = fPreviewSetting(w, 75) })
      .then(all { w' = fCommitSetting(w) })
      .then(all { assert(w.savedValue == 75), assert(w.notify == NOk), assert(safety), w' = w })

  run agentNoteRoundtripAndShareTest =
    init
      .then(all { w' = fOpenAgent(w) })
      .then(all { assert(canOpenNote(w)), w' = fOpenNote(w) })
      .then(all { assert(w.returnToAgent), assert(avatarPoseOf(w) == AvPeek), w' = fGoBack(w) })
      .then(all { assert(w.screen == SAgent), assert(not(w.returnToAgent)), w' = fOpenNote(w) })
      .then(all { w' = fNoteAddCell(w) })
      .then(all { assert(w.noteCells == 4), assert(w.noteCursor == 3), w' = fQjsStart(w, QNote) })
      .then(all { w' = fQjsFinish(w, false) })
      .then(all { assert(w.noteHasOutput), assert(canNoteShareToAgent(w)), w' = fNoteShareToAgent(w) })
      .then(all { assert(w.screen == SAgent), assert(w.notify == NOk), assert(safety), w' = w })

  run customEndpointsLifecycleTest =
    init
      .then(all { assert(w.endpointsCount == 4), w' = fAddEndpoint(w) })
      .then(all { assert(w.endpointsCount == 5), assert(w.activeEndpoint == 4), w' = fDeleteEndpoint(w) })
      .then(all { assert(w.endpointsCount == 4), assert(w.activeEndpoint == 3), assert(safety), w' = w })

  run internalPinAlwaysBlockedTest =
    init
      .then(all { w' = fOpenNote(w) })
      .then(all { w' = fQjsStart(w, QNote) })
      .then(all { w' = fAttemptPin(w, PinInternal, OpWrite) })
      .then(all { assert(w.pinBlockedCount == 1), assert(w.notify == NErr), w' = fAttemptPin(w, PinInternal, OpRead) })
      .then(all { assert(w.pinBlockedCount == 2), w' = fQjsFinish(w, true) })
      .then(all { assert(safety), w' = w })

  run guardReadOnlyBlocksWriteTest =
    init
      .then(all { w' = fSetGuard(w, GReadOnly) })
      .then(all { w' = fOpenNote(w) })
      .then(all { w' = fQjsStart(w, QNote) })
      .then(all { w' = fAttemptPin(w, PinExt, OpRead) })
      .then(all { assert(w.pinBlockedCount == 0), w' = fAttemptPin(w, PinExt, OpWrite) })
      .then(all { assert(w.pinBlockedCount == 1), w' = fQjsFinish(w, true) })
      .then(all { assert(safety), w' = w })

  run gracefulYieldUnderZclawAndAutoResumeTest =
    init
      .then(all { w' = fToggleExtLcd(w) })
      .then(all { w' = fMusicPlay(w) })
      .then(all { w' = fOpenEpub(w) })
      .then(all { assert(w.music == MPlaying), assert(canZclawStartTls(w)), w' = fZclawStartTls(w) })
      .then(all { assert(dramUsedKb(w) <= DRAM_LIMIT_KB), assert(canQjsStart(w, QAgent)), w' = fQjsStart(w, QAgent) })
      .then(all { assert(w.music == MYielded), assert(dramUsedKb(w) <= DRAM_LIMIT_KB), w' = fQjsFinish(w, false) })
      .then(all { w' = fZclawFinishTls(w) })
      .then(all { assert(w.music == MPlaying), assert(safety), w' = w })

  run signage3DFallsBackDuringProbeTest =
    init
      .then(all { w' = fToggleSignage(w) })
      .then(all { assert(avatarPoseOf(w) == Av3D), assert(canQjsStart(w, QProbe)), w' = fQjsStart(w, QProbe) })
      .then(all { assert(avatarPoseOf(w) == AvFull), assert(dramUsedKb(w) <= DRAM_LIMIT_KB), w' = fQjsFinish(w, false) })
      .then(all { assert(avatarPoseOf(w) == Av3D), assert(safety), w' = w })

  run signageShortcutSuspendsPickerTest =
    init
      .then(all { w' = fOpenHw(w) })
      .then(all { assert(canToggleSignage(w)), w' = fToggleSignage(w) })
      .then(all { assert(w.screen == SSignage), w' = fToggleSignage(w) })
      .then(all { w' = fBeginSettingEdit(w, EdPicking) })
      .then(all { w' = fPreviewSetting(w, 50) })
      .then(all { assert(canToggleSignage(w)), w' = fToggleSignage(w) })
      .then(all { assert(safety), assert(not(canCommitSetting(w))), w' = fGoBack(w) })
      .then(all { assert(w.settingEdit == EdPicking), assert(w.previewValue == 50), w' = fCancelSetting(w) })
      .then(all { w' = fBeginSettingEdit(w, EdText) })
      .then(all { assert(not(canToggleSignage(w))), w' = fCancelSetting(w) })
      .then(all { w' = fOpenAgent(w) })
      .then(all { w' = fOpenNote(w) })
      .then(all { assert(not(canToggleSignage(w))), assert(w.returnToAgent), assert(safety), w' = w })
}
