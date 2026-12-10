// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PresetBrowserView -- see PresetBrowserView.h. The drawing follows RigManagerView (the
// panel's dark glass list, same colours and row metrics), so the two browsers read as
// one surface; only the action keys differ (Save / Rename / Delete instead of Import).

#include "PresetBrowserView.h"

#include "IGraphics.h"

#include <algorithm>
#include <cctype>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
const IColor kBack(250, 18, 19, 21), kHead(255, 30, 32, 36), kRowAlt(255, 24, 25, 28), kLine(255, 52, 55, 61),
    kText(255, 214, 218, 224), kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0), kSel(255, 46, 52, 62),
    kCur(255, 70, 52, 18), kKeyFace(255, 44, 47, 53);
constexpr float kHeadH = 44, kRowH = 22, kPad = 12;

std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}
}  // namespace

PresetBrowserView::PresetBrowserView(const IRECT& bounds, LoadFn onLoad, SaveFn onSave, std::function<void()> onClose)
    : IControl(bounds), m_onLoad(std::move(onLoad)), m_onSave(std::move(onSave)), m_onClose(std::move(onClose)) {
  mIgnoreMouse = false;
}

IRECT PresetBrowserView::closeRect() const { return IRECT(mRECT.R - kPad - 26, mRECT.T + 9, mRECT.R - kPad, mRECT.T + 35); }
IRECT PresetBrowserView::searchRect() const { return IRECT(mRECT.R - kPad - 26 - 12 - 240, mRECT.T + 9, mRECT.R - kPad - 26 - 12, mRECT.T + 35); }
IRECT PresetBrowserView::deleteRect() const { const IRECT s = searchRect(); return IRECT(s.L - 12 - 74, s.T, s.L - 12, s.B); }
IRECT PresetBrowserView::renameRect() const { const IRECT d = deleteRect(); return IRECT(d.L - 6 - 80, d.T, d.L - 6, d.B); }
IRECT PresetBrowserView::saveRect() const { const IRECT r = renameRect(); return IRECT(r.L - 6 - 72, r.T, r.L - 6, r.B); }
IRECT PresetBrowserView::listRect() const {
  return IRECT(mRECT.L + kPad, mRECT.T + kHeadH, mRECT.R - kPad, mRECT.B - kPad);
}
int PresetBrowserView::visibleRows() const { return std::max(1, (int)(listRect().H() / kRowH)); }

void PresetBrowserView::Open(const std::string& currentPreset) {
  m_current = currentPreset;
  refresh();
  const auto it = std::find_if(m_rows.begin(), m_rows.end(),
                               [&](const PresetFile& p) { return p.name == m_current; });
  m_sel = it == m_rows.end() ? -1 : (int)(it - m_rows.begin());
  if (m_sel >= 0) ensureVisible(m_sel);
  Hide(false);
  SetDirty(false);
}

void PresetBrowserView::refresh() {
  m_rows = PresetBank::Scan();
  if (!m_search.empty()) {
    const std::string q = lower(m_search);
    m_rows.erase(std::remove_if(m_rows.begin(), m_rows.end(),
                                [&](const PresetFile& p) { return lower(p.name).find(q) == std::string::npos; }),
                 m_rows.end());
  }
  m_scroll = std::max(0, std::min(m_scroll, (int)m_rows.size() - visibleRows()));
  if (m_sel >= (int)m_rows.size()) m_sel = (int)m_rows.size() - 1;
  // the plugin's A/B auto-save shows up like any preset, but styled (IsAutoSlot, in Draw)
}

void PresetBrowserView::ensureVisible(int row) {
  const int n = visibleRows();
  if (row < m_scroll) m_scroll = row;
  if (row >= m_scroll + n) m_scroll = row - n + 1;
  m_scroll = std::max(0, std::min(m_scroll, std::max(0, (int)m_rows.size() - n)));
}

void PresetBrowserView::load(int row) {
  if (row < 0 || row >= (int)m_rows.size()) return;
  PresetFile& pf = m_rows[(size_t)row];
  if (!pf.error.empty()) {   // a broken file: refuse to load, show why in the header
    m_note = "'" + pf.name + "' " + pf.error;
    SetDirty(false);
    return;
  }
  m_sel = row;
  ensureVisible(row);
  if (m_onLoad && m_onLoad(pf.path)) {
    m_current = pf.name;
    m_note.clear();
  } else {
    m_note = "could not load '" + pf.name + "' (not a KernAmp preset?)";
  }
  SetDirty(false);
}

void PresetBrowserView::promptText(const IRECT& r, const char* current, int purpose) {
  m_textPurpose = purpose;
  GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), r, current);
}

void PresetBrowserView::doSave() {
  // default name: the loaded preset's (overwrite by name is the DAW convention), else "Preset N"
  std::string suggest = m_current.empty() ? "Preset " + std::to_string(m_rows.size() + 1) : m_current;
  // the entry box sits over the list's first row (inside this control's bounds: the
  // graphics layer clips children to nothing outside, and the caller keeps us in-bounds)
  promptText(IRECT(saveRect().L, mRECT.T + kHeadH + 2, saveRect().R, mRECT.T + kHeadH + 24), suggest.c_str(), 2);
}

void PresetBrowserView::doRename() {
  if (m_sel < 0 || m_sel >= (int)m_rows.size()) return;
  promptText(IRECT(renameRect().L, mRECT.T + kHeadH + 2, renameRect().R, mRECT.T + kHeadH + 24),
             m_rows[(size_t)m_sel].name.c_str(), 3);
}

void PresetBrowserView::doDelete() {
  if (m_sel < 0 || m_sel >= (int)m_rows.size()) return;
  std::string error;
  const std::string name = m_rows[(size_t)m_sel].name;
  if (!PresetBank::Remove(name, error)) {
    m_note = error + " '" + name + "'";
  } else {
    m_note = "deleted '" + name + "'";
    if (m_current == name) m_current.clear();
    m_sel = -1;
    refresh();
  }
  SetDirty(false);
}

void PresetBrowserView::Draw(IGraphics& g) {
  m_lastDrawnCurrent = m_current;
  const IText title(17.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText txt(13.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText dim(12.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText centre(12.f, kText, "Roboto-Regular", EAlign::Center, EVAlign::Middle);

  g.FillRect(kBack, mRECT);
  // header: title, folder, count, Save / Rename / Delete, search, close
  const IRECT head(mRECT.L, mRECT.T, mRECT.R, mRECT.T + kHeadH);
  g.FillRect(kHead, head);
  g.DrawText(title, "Presets", IRECT(head.L + kPad, head.T, head.L + 100, head.B));
  const std::string info = PresetBank::Folder() + "   " + std::to_string(m_rows.size()) + " presets" +
                            (m_note.empty() ? "" : "   |   " + m_note);
  g.DrawText(dim, info.c_str(), IRECT(head.L + 100, head.T, saveRect().L - 10, head.B));
  // the three action keys (drawn like the rubber keys, smaller): Save highlighted
  const IRECT svr = saveRect(), rnr = renameRect(), dlr = deleteRect();
  const IRECT* const keys[] = {&svr, &rnr, &dlr};
  for (const IRECT* rr : keys) {
    g.FillRoundRect(rr == &svr ? IColor(255, 58, 62, 70) : kKeyFace, *rr, 4.f);
    g.DrawRoundRect(kLine, *rr, 4.f);
  }
  g.DrawText(centre, "Save", saveRect());
  g.DrawText(centre, "Rename", renameRect());
  g.DrawText(centre, "Delete", deleteRect());
  const IRECT sr = searchRect();
  g.FillRoundRect(IColor(255, 12, 13, 15), sr, 4.f);
  g.DrawRoundRect(kLine, sr, 4.f);
  g.DrawText(m_search.empty() ? dim : txt, m_search.empty() ? "Search..." : m_search.c_str(), sr.GetPadded(-8.f));
  const IRECT cr = closeRect();
  g.FillRoundRect(kKeyFace, cr, 4.f);
  g.DrawLine(kText, cr.L + 8, cr.T + 8, cr.R - 8, cr.B - 8, nullptr, 1.5f);
  g.DrawLine(kText, cr.R - 8, cr.T + 8, cr.L + 8, cr.B - 8, nullptr, 1.5f);

  // rows: name (the file's), a marker on the loaded one, the A/B auto-save dimmed
  const IRECT lr = listRect();
  const int n = visibleRows();
  for (int i = 0; i < n && m_scroll + i < (int)m_rows.size(); ++i) {
    const int row = m_scroll + i;
    const PresetFile& pf = m_rows[(size_t)row];
    const IRECT rr(lr.L, lr.T + i * kRowH, lr.R, lr.T + (i + 1) * kRowH);
    const bool isCur = pf.name == m_current;
    g.FillRect(isCur ? kCur : row == m_sel ? kSel : (row % 2 ? kRowAlt : kBack), rr);
    if (isCur) g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
    std::string name = pf.name;
    if (PresetBank::IsAutoSlot(pf.name)) name += "   (the A/B compare slot)";
    if (!pf.error.empty()) name += "   -- " + pf.error;
    g.DrawText(isCur || row == m_sel ? txt : IText(13.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               name.c_str(), rr.GetHPadded(-6.f));
  }
  if (m_rows.empty())
    g.DrawText(IText(14.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               m_search.empty() ? "No presets yet -- click Save to keep the current sound" : "No presets match the search", lr);
  // scroll bar
  if ((int)m_rows.size() > n) {
    const float frac = (float)n / (float)m_rows.size(), pos = (float)m_scroll / (float)m_rows.size();
    g.FillRoundRect(IColor(255, 70, 74, 82), IRECT(lr.R - 4, lr.T + pos * lr.H(), lr.R, lr.T + (pos + frac) * lr.H()), 2.f);
  }
  g.DrawRect(kLine, mRECT);
}

void PresetBrowserView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  if (closeRect().Contains(x, y)) { Hide(true); if (m_onClose) m_onClose(); return; }
  if (saveRect().Contains(x, y)) { doSave(); return; }
  if (renameRect().Contains(x, y)) { doRename(); return; }
  if (deleteRect().Contains(x, y)) { doDelete(); return; }
  if (searchRect().Contains(x, y)) {
    promptText(searchRect(), m_search.c_str(), 1);
    return;
  }
  const IRECT lr = listRect();
  if (lr.Contains(x, y)) load(m_scroll + (int)((y - lr.T) / kRowH));
}

void PresetBrowserView::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  m_scroll = std::max(0, std::min(m_scroll - (int)std::lround(d * 3), std::max(0, (int)m_rows.size() - visibleRows())));
  SetDirty(false);
}

bool PresetBrowserView::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (IsHidden()) return false;
  if (key.VK == kVK_ESCAPE) { Hide(true); if (m_onClose) m_onClose(); return true; }
  if (key.VK == kVK_DOWN && !m_rows.empty()) { load(std::min((int)m_rows.size() - 1, m_sel + 1)); return true; }
  if (key.VK == kVK_UP && !m_rows.empty()) { load(std::max(0, m_sel - 1)); return true; }
  return false;
}

void PresetBrowserView::OnTextEntryCompletion(const char* str, int valIdx) {
  const std::string text = str ? str : "";
  if (m_textPurpose == 1) {          // search
    m_search = text;
    m_scroll = 0;
    refresh();
  } else if (m_textPurpose == 2) {   // save: the plugin names/handles collisions, returns the final name
    std::string name = text;
    std::string error;
    if (name.empty()) { /* cancelled or blank: nothing */ }
    else if (m_onSave && m_onSave(name)) {
      m_current = name;
      m_note = "saved '" + name + "'";
      refresh();
      const auto it = std::find_if(m_rows.begin(), m_rows.end(), [&](const PresetFile& p) { return p.name == name; });
      if (it != m_rows.end()) { m_sel = (int)(it - m_rows.begin()); ensureVisible(m_sel); }
    } else {
      m_note = "not saved" + (name.empty() ? std::string() : " ('" + name + "')");
    }
  } else if (m_textPurpose == 3) {   // rename the selected preset's file
    std::string error;
    if (m_sel >= 0 && m_sel < (int)m_rows.size() && !text.empty()) {
      const std::string from = m_rows[(size_t)m_sel].name;
      if (PresetBank::Rename(from, text, error)) {
        if (m_current == from) m_current = text;
        m_note = "renamed '" + from + "' to '" + text + "'";
        refresh();
        const auto it = std::find_if(m_rows.begin(), m_rows.end(), [&](const PresetFile& p) { return p.name == text; });
        if (it != m_rows.end()) m_sel = (int)(it - m_rows.begin());
      } else {
        m_note = error;
      }
    }
  }
  SetDirty(false);
}

}  // namespace kernamp
