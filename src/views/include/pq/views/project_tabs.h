#pragma once

// The window's project tabs as the views see them (TB.5; docs/plans/TB.md): several projects open at once, one shown.
// The app implements it (ShellApp); a context without one (tests, scenes) has the one project, as before.
//
// Every request returns at once and is done when the event in hand is over: showing or closing a tab replaces the widget
// tree the request came from.
//
// UI thread only.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/views/view_context.h"

namespace pq::views {

class ProjectTabs {
public:
  struct Tab {
    uint32_t id = 0;   // ≥ 1, never used again in this run
    std::string name;  // the project's
    std::string dir;   // its folder ("" untitled)
    bool changed = false;
    bool shown = false;
    bool operator==(const Tab&) const = default;
  };
  struct Listener {  // called after tabs() changed
    virtual void projectTabsChanged() = 0;

  protected:
    ~Listener() = default;
  };
  virtual ~ProjectTabs() = default;
  virtual std::vector<Tab> tabs() const = 0;  // in the strip's order
  virtual size_t tabCount() const = 0;
  virtual bool shows(const ViewContext& /*asking*/) const { return true; }  // SS.1: its project is the one shown

  virtual void showTab(uint32_t id) = 0;
  virtual void stepTab(int by) = 0;         // the next (1) or the previous (−1) one, round the ends
  virtual void closeTab(uint32_t id) = 0;   // 0: the one shown; asks about unsaved changes
  virtual void newTab() = 0;                // an untitled project
  virtual void openTab(std::string dirUtf8) = 0;          // a project; one that is open already is shown
  virtual void importTab(std::string alsPathUtf8) = 0;    // an Ableton Live Set as a new project
  // TB.7: what an earlier run left (ViewContext::staleRecordings), each in a tab of its own: the autosaved document, or a
  // new project with the takes. An untouched untitled project gives its place; a project that is open already is replaced
  // there, after "save changes?". Then `rest`, and whatever could not go ahead, is offered in the tab shown.
  using Sessions = std::vector<ViewContext::StaleRecordings>;
  virtual void recoverTabs(Sessions sessions, Sessions rest) = 0;
  // The name of the open project saved in `dirUtf8`, other than `asking`'s ("" none): two tabs never share a folder.
  virtual std::string projectOpenIn(std::string_view dirUtf8, const ViewContext& asking) const = 0;

  void addListener(Listener* l) { listeners_.push_back(l); }
  void removeListener(Listener* l) { std::erase(listeners_, l); }

protected:
  void notifyTabs() {  // (a listener adds and removes none)
    for (Listener* l : listeners_) l->projectTabsChanged();
  }

private:
  std::vector<Listener*> listeners_;
};

// The projects among dropped paths, as folders: a folder with a project file in it, or that file. Empty when any of the
// paths is something else (TB.6).
std::vector<std::string> droppedProjects(const std::vector<std::string>& paths);

}  // namespace pq::views
