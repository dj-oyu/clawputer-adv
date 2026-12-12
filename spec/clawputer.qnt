// -*- mode: Bluespec; -*-
// clawputer-adv の状態遷移・資源調停（334 KiB DRAM）・安全不変条件の形式仕様。
// 参照: docs/spec.md
//
// 状態は 1 つのレコード w: World にまとめ、すべての遷移を
// 「条件 canX(w)」と「純粋関数 fX(w)」の組で定義する。
// C 実装 (components/cp_core) はこれを 1 対 1 で写像する。
module clawputer {
  // ============================================================
  // 型定義
  // ============================================================
  type Screen = SHome | SAgent | SNote | SEpub | SHw | SSignage
  type BgMode = BgExpressive | BgQuiet | BgSignage
  type BgScene = ScWave | ScOcean | ScSolar | ScFlower
  type AvatarPose = AvFull | AvPeek | Av3D
  type GuardPolicy = GExtOnly | GReadOnly | GLocked
  type PinKind = PinExt | PinInternal
  type PinOp = OpRead | OpWrite
  type SettingEdit = EdNone | EdPicking | EdText
  type QjsOwner = QNone | QAgent | QNote | QProbe | QDiagnostic
  type MusicState = MStopped | MPlaying | MYielded
  type NotifyLevel = NNone | NInfo | NOk | NWarn | NErr

  pure val DRAM_LIMIT_KB = 334
  pure val MAX_ENDPOINTS = 8
  pure val MAX_PROBES = 4

  type World = {
    screen: Screen,
    extLcd: bool,
    scene: BgScene,
    wifiOn: bool,
    wifiConnected: bool,
    music: MusicState,
    musicHud: bool,
    guard: GuardPolicy,
    endpointsCount: int,
    activeEndpoint: int,
    settingEdit: SettingEdit,
    savedValue: int,
    previewValue: int,
    returnToAgent: bool,
    noteCells: int,
    noteCursor: int,
    noteHasOutput: bool,
    probesActive: int,
    tlsActive: bool,
    qjs: QjsOwner,
    heavyBgYielded: bool,
    notify: NotifyLevel,
    pinBlockedCount: int,
  }

  // ============================================================
  // 純粋な方針・派生関数
  // ============================================================
  pure def bgModeOf(w: World): BgMode =
    if (w.screen == SHome) BgExpressive
    else if (w.screen == SSignage) BgSignage
    else BgQuiet

  pure def avatarPoseOf(w: World): AvatarPose =
    if (w.screen == SSignage and not(w.tlsActive) and w.qjs == QNone) Av3D
    else if (w.screen == SHome or w.screen == SSignage) AvFull
    else AvPeek

  // 内部バス (LCD/SD/KB/I2S) はいかなるポリシーでもアクセス禁止
  pure def pinAllowed(g: GuardPolicy, pin: PinKind, op: PinOp): bool =
    if (pin == PinInternal) false
    else if (g == GLocked) false
    else if (g == GReadOnly) op == OpRead
    else true

  pure def bgDramKb(w: World): int =
    if (w.screen == SSignage) 2
    else if (w.scene == ScFlower and bgModeOf(w) == BgExpressive and not(w.heavyBgYielded)) 32
    else 8

  pure def dramUsedKb(w: World): int =
    78
      + (if (w.wifiOn) 37 else 0)
      + (if (w.extLcd) 12 else 0)
      + bgDramKb(w)
      + (if (avatarPoseOf(w) == Av3D) 68 else 6)
      + (if (w.music == MPlaying) 46 else 4)
      + (if (w.screen == SEpub) 44 else 0)
      + (if (w.tlsActive) 54 else 0)
      + (if (w.qjs != QNone) 62 else 0)

  // zclaw / QuickJS 優先の Graceful Yield 適用
  pure def applyYield(w: World): World = {
    val w1 =
      if (w.scene == ScFlower and (w.tlsActive or w.qjs != QNone))
        { ...w, heavyBgYielded: true }
      else w
    if (dramUsedKb(w1) > DRAM_LIMIT_KB and w1.music == MPlaying)
      { ...w1, music: MYielded }
    else w1
  }

  // zclaw / QuickJS が両方終わったら退避していた資源を自動復帰
  pure def releaseYieldIfIdle(w: World): World =
    if (not(w.tlsActive) and w.qjs == QNone) {
      val w1 = { ...w, heavyBgYielded: false }
      if (w1.music == MYielded and dramUsedKb({ ...w1, music: MPlaying }) <= DRAM_LIMIT_KB)
        { ...w1, music: MPlaying }
      else if (w1.music == MYielded)
        { ...w1, music: MStopped }
      else w1
    } else w

  // ============================================================
  // 初期状態
  // ============================================================
  pure val initWorld: World = {
    screen: SHome,
    extLcd: false,
    scene: ScWave,
    wifiOn: true,
    wifiConnected: true,
    music: MStopped,
    musicHud: false,
    guard: GExtOnly,
    endpointsCount: 4,
    activeEndpoint: 0,
    settingEdit: EdNone,
    savedValue: 100,
    previewValue: 100,
    returnToAgent: false,
    noteCells: 3,
    noteCursor: 0,
    noteHasOutput: false,
    probesActive: 1,
    tlsActive: false,
    qjs: QNone,
    heavyBgYielded: false,
    notify: NNone,
    pinBlockedCount: 0,
  }

  // ============================================================
  // 遷移の条件 (canX) と純粋関数 (fX)
  // ============================================================

  // --- 画面遷移 ---
  pure def canOpenAgent(w: World): bool =
    w.screen == SHome and w.settingEdit == EdNone

  pure def fOpenAgent(w: World): World =
    { ...w, screen: SAgent, returnToAgent: false }

  pure def canOpenNote(w: World): bool =
    (w.screen == SHome and w.settingEdit == EdNone) or w.screen == SAgent

  pure def fOpenNote(w: World): World =
    { ...w, screen: SNote, returnToAgent: w.screen == SAgent }

  pure def canOpenEpub(w: World): bool =
    w.screen == SHome and w.settingEdit == EdNone and
      dramUsedKb(applyYield({ ...w, screen: SEpub })) <= DRAM_LIMIT_KB

  pure def fOpenEpub(w: World): World =
    applyYield({ ...w, screen: SEpub })

  pure def canOpenHw(w: World): bool =
    w.screen == SHome and w.settingEdit == EdNone

  pure def fOpenHw(w: World): World =
    { ...w, screen: SHw }

  pure def canToggleSignage(w: World): bool =
    (w.screen != SNote and w.settingEdit != EdText and
      dramUsedKb(applyYield({ ...w, screen: SSignage })) <= DRAM_LIMIT_KB)
    or w.screen == SSignage

  pure def fToggleSignage(w: World): World =
    if (w.screen == SSignage) releaseYieldIfIdle({ ...w, screen: SHome })
    else applyYield({ ...w, screen: SSignage })

  pure def canGoBack(w: World): bool =
    w.screen != SHome and w.qjs != QNote

  pure def fGoBack(w: World): World =
    if (w.screen == SNote and w.returnToAgent)
      { ...w, screen: SAgent, returnToAgent: false, notify: NOk }
    else
      releaseYieldIfIdle({ ...w, screen: SHome, returnToAgent: false })

  // --- 外部 LCD (MSP2807) ---
  pure def canToggleExtLcd(w: World): bool =
    w.extLcd or dramUsedKb(applyYield({ ...w, extLcd: true })) <= DRAM_LIMIT_KB

  pure def fToggleExtLcd(w: World): World =
    if (w.extLcd) { ...w, extLcd: false }
    else applyYield({ ...w, extLcd: true })

  // --- 常駐音楽サービス (Opt+M) ---
  pure def canMusicPlay(w: World): bool =
    w.music == MStopped and dramUsedKb({ ...w, music: MPlaying }) <= DRAM_LIMIT_KB

  pure def fMusicPlay(w: World): World =
    { ...w, music: MPlaying }

  pure def canMusicStop(w: World): bool =
    w.music != MStopped

  pure def fMusicStop(w: World): World =
    { ...w, music: MStopped }

  pure def canToggleMusicHud(w: World): bool = true

  pure def fToggleMusicHud(w: World): World =
    { ...w, musicHud: not(w.musicHud) }

  // --- 設定 2 モード (閲覧 <-> 編集 / 確定 / 取消) ---
  pure def canBeginSettingEdit(w: World, mode: SettingEdit): bool =
    w.screen == SHome and w.settingEdit == EdNone and mode != EdNone

  pure def fBeginSettingEdit(w: World, mode: SettingEdit): World =
    { ...w, settingEdit: mode, previewValue: w.savedValue }

  pure def canPreviewSetting(w: World, v: int): bool =
    w.screen == SHome and w.settingEdit != EdNone and v >= 0 and v <= 100

  pure def fPreviewSetting(w: World, v: int): World =
    { ...w, previewValue: v }

  pure def canCommitSetting(w: World): bool =
    w.screen == SHome and w.settingEdit != EdNone

  pure def fCommitSetting(w: World): World =
    { ...w, settingEdit: EdNone, savedValue: w.previewValue, notify: NOk }

  pure def canCancelSetting(w: World): bool =
    w.screen == SHome and w.settingEdit != EdNone

  pure def fCancelSetting(w: World): World =
    { ...w, settingEdit: EdNone, previewValue: w.savedValue }

  // --- Wi-Fi / 背景 / Guard / カスタムエンドポイント ---
  pure def canSetWifi(w: World, on: bool): bool =
    if (on)
      not(w.wifiOn) and dramUsedKb(applyYield({ ...w, wifiOn: true, wifiConnected: true })) <= DRAM_LIMIT_KB
    else
      w.wifiOn and not(w.tlsActive)

  pure def fSetWifi(w: World, on: bool): World =
    if (on) applyYield({ ...w, wifiOn: true, wifiConnected: true })
    else { ...w, wifiOn: false, wifiConnected: false }

  pure def canSetScene(w: World, sc: BgScene): bool =
    w.screen == SHome and dramUsedKb(applyYield({ ...w, scene: sc })) <= DRAM_LIMIT_KB

  pure def fSetScene(w: World, sc: BgScene): World =
    applyYield({ ...w, scene: sc })

  pure def canSetGuard(w: World, g: GuardPolicy): bool =
    w.screen == SHome

  pure def fSetGuard(w: World, g: GuardPolicy): World =
    { ...w, guard: g }

  pure def canAddEndpoint(w: World): bool =
    w.screen == SHome and w.endpointsCount < MAX_ENDPOINTS

  pure def fAddEndpoint(w: World): World =
    { ...w, endpointsCount: w.endpointsCount + 1, activeEndpoint: w.endpointsCount, notify: NOk }

  pure def canSelectEndpoint(w: World, idx: int): bool =
    w.screen == SHome and idx >= 0 and idx < w.endpointsCount

  pure def fSelectEndpoint(w: World, idx: int): World =
    { ...w, activeEndpoint: idx }

  pure def canDeleteEndpoint(w: World): bool =
    w.screen == SHome and w.endpointsCount > 1

  pure def fDeleteEndpoint(w: World): World = {
    val nextCount = w.endpointsCount - 1
    val nextAct = if (w.activeEndpoint >= nextCount) nextCount - 1 else w.activeEndpoint
    { ...w, endpointsCount: nextCount, activeEndpoint: nextAct, notify: NWarn }
  }

  // --- ノートブック (セル追加 / 移動 / AI共有) ---
  pure def canNoteAddCell(w: World): bool =
    w.screen == SNote and w.noteCells < 32

  pure def fNoteAddCell(w: World): World =
    { ...w, noteCells: w.noteCells + 1, noteCursor: w.noteCells }

  pure def canNoteMoveCell(w: World, delta: int): bool =
    w.screen == SNote and w.noteCursor + delta >= 0 and w.noteCursor + delta < w.noteCells

  pure def fNoteMoveCell(w: World, delta: int): World =
    { ...w, noteCursor: w.noteCursor + delta }

  pure def canNoteShareToAgent(w: World): bool =
    w.screen == SNote and w.qjs == QNone

  pure def fNoteShareToAgent(w: World): World =
    { ...w, screen: SAgent, returnToAgent: false, notify: NOk }

  // --- プローブ / zclaw TLS / QuickJS ワンショット ---
  pure def canToggleProbe(w: World, add: bool): bool =
    if (add) w.probesActive < MAX_PROBES else w.probesActive > 0

  pure def fToggleProbe(w: World, add: bool): World =
    { ...w, probesActive: if (add) w.probesActive + 1 else w.probesActive - 1 }

  pure def canZclawStartTls(w: World): bool =
    w.wifiConnected and not(w.tlsActive) and
      dramUsedKb(applyYield({ ...w, tlsActive: true })) <= DRAM_LIMIT_KB

  pure def fZclawStartTls(w: World): World =
    applyYield({ ...w, tlsActive: true })

  pure def canZclawFinishTls(w: World): bool =
    w.tlsActive and w.qjs != QAgent

  pure def fZclawFinishTls(w: World): World =
    releaseYieldIfIdle({ ...w, tlsActive: false })

  pure def canQjsStart(w: World, owner: QjsOwner): bool =
    w.qjs == QNone and owner != QNone
      and (owner != QNote or w.screen == SNote)
      and (owner != QProbe or w.probesActive > 0)
      and (owner != QAgent or w.tlsActive)
      and dramUsedKb(applyYield({ ...w, qjs: owner })) <= DRAM_LIMIT_KB

  pure def fQjsStart(w: World, owner: QjsOwner): World =
    applyYield({ ...w, qjs: owner })

  pure def canQjsFinish(w: World, isErr: bool): bool =
    w.qjs != QNone

  pure def fQjsFinish(w: World, isErr: bool): World = {
    val hasOut = if (w.qjs == QNote) true else w.noteHasOutput
    val notif = if (isErr) NErr else NOk
    releaseYieldIfIdle({ ...w, qjs: QNone, noteHasOutput: hasOut, notify: notif })
  }

  // 物理ピンアクセス試行（QuickJS 実行中のみ。保護ピン・ポリシー違反は必ず遮断）
  pure def canAttemptPin(w: World): bool =
    w.qjs != QNone

  pure def fAttemptPin(w: World, pin: PinKind, op: PinOp): World =
    if (pinAllowed(w.guard, pin, op)) w
    else { ...w, pinBlockedCount: w.pinBlockedCount + 1, notify: NErr }

  // ============================================================
  // 状態変数とアクション（モデル検査・シミュレーション用）
  // ============================================================
  var w: World

  action init = { w' = initWorld }

  action step = any {
    { all { canOpenAgent(w), w' = fOpenAgent(w) } },
    { all { canOpenNote(w), w' = fOpenNote(w) } },
    { all { canOpenEpub(w), w' = fOpenEpub(w) } },
    { all { canOpenHw(w), w' = fOpenHw(w) } },
    { all { canToggleSignage(w), w' = fToggleSignage(w) } },
    { all { canGoBack(w), w' = fGoBack(w) } },
    { all { canToggleExtLcd(w), w' = fToggleExtLcd(w) } },
    { all { canMusicPlay(w), w' = fMusicPlay(w) } },
    { all { canMusicStop(w), w' = fMusicStop(w) } },
    { all { canToggleMusicHud(w), w' = fToggleMusicHud(w) } },
    { nondet m = oneOf(Set(EdPicking, EdText)); all { canBeginSettingEdit(w, m), w' = fBeginSettingEdit(w, m) } },
    { nondet v = oneOf(Set(25, 50, 75, 100)); all { canPreviewSetting(w, v), w' = fPreviewSetting(w, v) } },
    { all { canCommitSetting(w), w' = fCommitSetting(w) } },
    { all { canCancelSetting(w), w' = fCancelSetting(w) } },
    { nondet on = oneOf(Set(true, false)); all { canSetWifi(w, on), w' = fSetWifi(w, on) } },
    { nondet sc = oneOf(Set(ScWave, ScOcean, ScSolar, ScFlower)); all { canSetScene(w, sc), w' = fSetScene(w, sc) } },
    { nondet g = oneOf(Set(GExtOnly, GReadOnly, GLocked)); all { canSetGuard(w, g), w' = fSetGuard(w, g) } },
    { all { canAddEndpoint(w), w' = fAddEndpoint(w) } },
    { nondet idx = oneOf(Set(0, 1, 2, 3)); all { canSelectEndpoint(w, idx), w' = fSelectEndpoint(w, idx) } },
    { all { canDeleteEndpoint(w), w' = fDeleteEndpoint(w) } },
    { all { canNoteAddCell(w), w' = fNoteAddCell(w) } },
    { nondet d = oneOf(Set(-1, 1)); all { canNoteMoveCell(w, d), w' = fNoteMoveCell(w, d) } },
    { all { canNoteShareToAgent(w), w' = fNoteShareToAgent(w) } },
    { nondet add = oneOf(Set(true, false)); all { canToggleProbe(w, add), w' = fToggleProbe(w, add) } },
    { all { canZclawStartTls(w), w' = fZclawStartTls(w) } },
    { all { canZclawFinishTls(w), w' = fZclawFinishTls(w) } },
    { nondet o = oneOf(Set(QAgent, QNote, QProbe, QDiagnostic)); all { canQjsStart(w, o), w' = fQjsStart(w, o) } },
    { nondet err = oneOf(Set(true, false)); all { canQjsFinish(w, err), w' = fQjsFinish(w, err) } },
    { nondet p = oneOf(Set(PinExt, PinInternal)); nondet op = oneOf(Set(OpRead, OpWrite)); all { canAttemptPin(w), w' = fAttemptPin(w, p, op) } },
  }

  // ============================================================
  // 安全不変条件 (safety)
  // ============================================================
  val invDramBudget = dramUsedKb(w) <= DRAM_LIMIT_KB
  val invWifiHierarchy = w.wifiConnected implies w.wifiOn
  val invTlsRequiresWifi = w.tlsActive implies w.wifiConnected
  val invEndpointsValid = w.endpointsCount >= 1 and w.endpointsCount <= MAX_ENDPOINTS
    and w.activeEndpoint >= 0 and w.activeEndpoint < w.endpointsCount
  val invNoteCursorValid = w.noteCells >= 1 and w.noteCursor >= 0 and w.noteCursor < w.noteCells
  val invProbesValid = w.probesActive >= 0 and w.probesActive <= MAX_PROBES
  val invSettingEditScreen =
    (w.settingEdit != EdNone) implies
      (w.screen == SHome or (w.settingEdit == EdPicking and w.screen == SSignage))
  val invReturnToAgentOnlyOnNote = w.returnToAgent implies (w.screen == SNote)
  val invYieldedOnlyWhenBusy = (w.music == MYielded) implies (w.tlsActive or w.qjs != QNone)
  val invInternalPinNeverAllowed =
    not(pinAllowed(w.guard, PinInternal, OpRead)) and not(pinAllowed(w.guard, PinInternal, OpWrite))
  val invAvatarPeekInQuiet =
    (bgModeOf(w) == BgQuiet) implies (avatarPoseOf(w) == AvPeek)
  val invSignageFallsBackUnderLoad =
    (w.screen == SSignage and (w.tlsActive or w.qjs != QNone)) implies (avatarPoseOf(w) != Av3D)

  val safety = and {
    invDramBudget,
    invWifiHierarchy,
    invTlsRequiresWifi,
    invEndpointsValid,
    invNoteCursorValid,
    invProbesValid,
    invSettingEditScreen,
    invReturnToAgentOnlyOnNote,
    invYieldedOnlyWhenBusy,
    invInternalPinNeverAllowed,
    invAvatarPeekInQuiet,
    invSignageFallsBackUnderLoad,
  }
}
