#pragma once

#include <helpers/ui/BaseUITask.h>
#include <helpers/CommonCLI.h>
#include <helpers/ui/FrontPage.h>

#define MECON_UI_FRONT_PAGE 1   // this screen has the Repeater's front page (setFrontFill); a board's own screen may not

// Fills the front page's state from the mesh and the network (main.cpp knows them; broker is a buffer for its name).
typedef void (*FrontFill)(FrontPage::State& st, char* broker, size_t cap);

class UITask : public BaseUITask {
  unsigned long _next_read;
  int _prevBtnState;
  NodePrefs* _node_prefs;
  char _version_info[32];
  const char* _role_label;
  const char* _firmware_version = "";
  unsigned long _powering_off_at = 0;
  unsigned long _started_at = 0;
  FrontFill _front_fill = nullptr;   // set by the Repeater: the front page comes first (docs/UI.md)
  uint8_t _page = 0;   // with a front page: 0 the operational front page, 1 the stock radio page; a click moves on

  void renderHeader(uint8_t pages);

protected:
  long renderCurrScreen() override;

public:
  UITask(mesh::MainBoard* board, DisplayDriver* display) : BaseUITask(board, display) { _next_read = 0; }
  void begin(NodePrefs* node_prefs, const char* build_date, const char* firmware_version, const char* role_lbl);

  void setFrontFill(FrontFill fill) { _front_fill = fill; }

  void loop() override;
};
