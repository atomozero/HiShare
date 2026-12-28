#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <time.h>
#include <app/Application.h>
#include <app/MessageRunner.h>
#include <app/Roster.h>
#include <stdlib.h>
#include <unistd.h>
#include <OS.h>

#include <interface/Alert.h>
#include <interface/Box.h>
#include <interface/Button.h>
#include <interface/Font.h>
#include <interface/Menu.h>
#include <interface/MenuItem.h>
#include <interface/MenuBar.h>
#include <interface/ScrollBar.h>
#include <interface/Screen.h>
#include <interface/ScrollBar.h>
#include <interface/ScrollView.h>
#include <interface/Input.h>
#include <interface/PopUpMenu.h>
#include <interface/Bitmap.h>
#include <interface/LayoutBuilder.h>
#include <interface/GroupLayout.h>
#include <IconUtils.h>

#include <storage/File.h>
#include <storage/Path.h>     
#include <storage/FindDirectory.h>     
#include <storage/NodeMonitor.h>     
#include <storage/Resources.h>     

#include <support/Beep.h>

#include <translation/BitmapStream.h>
#include <translation/TranslationUtils.h>
#include <translation/TranslatorRoster.h>
#include <translation/TranslatorFormats.h>

#include "ColumnListView.h"
#include "CLVColumnLabelView.h"
#include "CLVColumn.h"
#include "SplitPane.h"
#include "ShareApplication.h"
#include "ShareStrings.h"
#include "ServerDirectory.h"
#include "ShareUtils.h"
#include "PrivateChatWindow.h"

#include "util/StringTokenizer.h"
#include "util/Socket.h"
#include "dataio/TCPSocketDataIO.h"
#include "iogateway/MessageIOGateway.h"
#include "message/Message.h"
#include "reflector/StorageReflectConstants.h"
#include "regex/PathMatcher.h"
#include "util/NetworkUtilityFunctions.h"
#include "iogateway/PlainTextMessageIOGateway.h"

#include "ShareWindow.h"
#include "ShareNetClient.h"
#include "ShareSettingsWindow.h"
#include "ShareFileTransfer.h"
#include "ShareColumn.h"
#include "ShareMIMEInfo.h"
#include "RemoteUserItem.h"
#include "RemoteFileItem.h"
#include "RemoteInfo.h"
#include "ColorPicker.h"
#include "PirateDemo.h"

namespace beshare {

// A modern status header (inspired by LocalSend's HeaderView): the app icon, the
// local user name in bold, a server/connection sub-line, and a coloured status dot.
// All colours come from ui_color() so it tracks the Haiku light/dark theme.
#define HEADER_BANNER_HEIGHT 52.0f

class HeaderBanner : public BView
{
public:
   HeaderBanner(BRect frame)
      : BView(frame, "headerBanner", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP, B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
      , _icon(NULL), _state(0), _iconClicks(0), _lastIconClick(0)
      , _statusMenu(NULL)
   {
      SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
      BResources * rsrc = be_app->AppResources();
      if (rsrc)
      {
         size_t sz;
         const void * data = rsrc->LoadResource(B_VECTOR_ICON_TYPE, "BEOS:ICON", &sz);
         if (data)
         {
            _icon = new BBitmap(BRect(0, 0, 31, 31), B_RGBA32);
            if (BIconUtils::GetVectorIcon((const uint8 *)data, sz, _icon) != B_OK) { delete _icon; _icon = NULL; }
         }
      }
   }
   virtual ~HeaderBanner() { delete _icon; delete _statusMenu; }

   // state: 0 = offline, 1 = connecting, 2 = connected
   void SetInfo(const char * name, const char * sub, int state)
   {
      _name = name ? name : "";
      _sub  = sub  ? sub  : "";
      _state = state;
      Invalidate();
   }

   // The user-presence string shown on the quick-status chip (dot + text + arrow),
   // drawn in the same visual language as the connection indicator.
   void SetStatus(const char * status) { _userStatus = status ? status : ""; Invalidate(); }

   // The popup opened when the status chip is clicked (owned here).
   void SetStatusMenu(BPopUpMenu * m) { delete _statusMenu; _statusMenu = m; }

   static rgb_color Blend(const rgb_color & a, const rgb_color & b, float t)
   {
      rgb_color c;
      c.red   = (uint8)(a.red   + t * (b.red   - a.red));
      c.green = (uint8)(a.green + t * (b.green - a.green));
      c.blue  = (uint8)(a.blue  + t * (b.blue  - a.blue));
      c.alpha = 255;
      return c;
   }

   virtual void Draw(BRect)
   {
      BRect b = Bounds();
      const rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
      const rgb_color text = ui_color(B_PANEL_TEXT_COLOR);
      const rgb_color top  = tint_color(base, 0.96f);

      // Subtle vertical gradient.
      for (float y = b.top; y <= b.bottom; y++)
      {
         float t = (b.Height() > 0) ? (y - b.top) / b.Height() : 0.0f;
         SetHighColor(Blend(top, base, t));
         StrokeLine(BPoint(b.left, y), BPoint(b.right, y));
      }
      // Bottom hairline separator.
      SetHighColor(tint_color(base, B_DARKEN_2_TINT));
      StrokeLine(BPoint(b.left, b.bottom), BPoint(b.right, b.bottom));

      float x = 12.0f;
      const float midY = (b.top + b.bottom) / 2.0f;

      if (_icon)
      {
         SetDrawingMode(B_OP_ALPHA);
         DrawBitmap(_icon, BPoint(x, midY - 16.0f));
         SetDrawingMode(B_OP_COPY);
         x += 44.0f;
      }

      // Local user name (bold) on the upper line.
      BFont nf(be_bold_font); nf.SetSize(15.0f); SetFont(&nf);
      SetHighColor(text);
      DrawString(_name(), BPoint(x, midY - 3.0f));

      // Server / connection sub-line (dimmed).
      BFont sf(be_plain_font); sf.SetSize(11.0f); SetFont(&sf);
      SetHighColor(Blend(text, base, 0.42f));
      DrawString(_sub(), BPoint(x, midY + 13.0f));

      // Status dot + label, right-aligned.
      const char * slabel = (_state == 2) ? str(STR_STATUS_CONNECTED) : (_state == 1) ? str(STR_STATUS_CONNECTING) : str(STR_STATUS_OFFLINE);
      rgb_color sdot = (_state == 2) ? (rgb_color){  60, 175,  85, 255 }
                     : (_state == 1) ? (rgb_color){ 225, 165,  45, 255 }
                                     : (rgb_color){ 180,  75,  75, 255 };
      BFont pf(be_plain_font); pf.SetSize(12.0f); SetFont(&pf);
      float lw = pf.StringWidth(slabel);
      float rx = b.right - 14.0f - lw;
      SetHighColor(Blend(text, base, 0.15f));
      DrawString(slabel, BPoint(rx, midY + 4.0f));
      SetHighColor(sdot);
      FillEllipse(BRect(rx - 17.0f, midY - 4.0f, rx - 9.0f, midY + 4.0f));

      // Quick user-status chip (presence dot + text + arrow), grouped just left of the
      // connection indicator, in the same flat style.  (rx / the connection dot were
      // computed just above; the chip ends a small gap before that dot.)
      if (_userStatus.Length() > 0)
      {
         BFont uf(be_plain_font); uf.SetSize(12.0f); SetFont(&uf);
         const char * arrow = "\xE2\x96\xBE";                 // ▾
         const float dotW = 8.0f, g1 = 6.0f, g2 = 5.0f;
         float tw = uf.StringWidth(_userStatus());
         float aw = uf.StringWidth(arrow);
         float chipRight = (rx - 17.0f) - 14.0f;              // just left of the connection dot
         float chipLeft  = chipRight - (dotW + g1 + tw + g2 + aw);
         float ty = midY + 4.0f;
         // Blue when present, amber when away — deliberately NOT the connection dot's
         // green, so the two adjacent indicators read as distinct things.
         bool away = (strcasecmp(_userStatus(), "away") == 0);
         rgb_color pdot = away ? (rgb_color){ 225, 165, 45, 255 } : (rgb_color){ 70, 130, 205, 255 };
         SetHighColor(pdot);
         FillEllipse(BRect(chipLeft, midY - 4.0f, chipLeft + dotW, midY + 4.0f));
         SetHighColor(Blend(text, base, 0.15f));
         DrawString(_userStatus(), BPoint(chipLeft + dotW + g1, ty));
         SetHighColor(Blend(text, base, 0.40f));
         DrawString(arrow, BPoint(chipLeft + dotW + g1 + tw + g2, ty));
         _statusChipRect.Set(chipLeft - 4.0f, midY - 12.0f, chipRight + 2.0f, midY + 12.0f);
      }
      else _statusChipRect = BRect();
   }

   // Easter egg: 10 clicks on the app icon opens the pirate cracktro.
   virtual void MouseDown(BPoint where)
   {
      const float midY = (Bounds().top + Bounds().bottom) / 2.0f;
      BRect iconRect(12.0f, midY - 16.0f, 12.0f + 31.0f, midY + 15.0f);
      if (iconRect.Contains(where))
      {
         bigtime_t now = system_time();
         if (now - _lastIconClick > 1500000) _iconClicks = 0;   // reset if clicks are slow
         _lastIconClick = now;
         if (++_iconClicks >= 10)
         {
            _iconClicks = 0;
            (new PirateDemoWindow())->Show();
         }
      }
      else if ((_statusMenu != NULL)&&(_statusChipRect.IsValid())&&(_statusChipRect.Contains(where)))
      {
         // Open the quick-status popup just below the chip; items deliver to their
         // targets asynchronously (set via SetTargetForItems in ShareWindow).
         BPoint pt = ConvertToScreen(BPoint(_statusChipRect.left, _statusChipRect.bottom + 2.0f));
         _statusMenu->Go(pt, true, false, true);
      }
      else BView::MouseDown(where);
   }

private:
   BBitmap * _icon;
   String    _name, _sub;
   int       _state;
   int       _iconClicks;
   bigtime_t _lastIconClick;
   String       _userStatus;
   BPopUpMenu * _statusMenu;
   BRect        _statusChipRect;
};

// A small flat icon button for the quick-action toolbar.  Renders an HVIF vector
// icon from our app resources (falling back to a hand-drawn glyph if the resource
// is missing) with hover/pressed feedback, a tooltip, and posts its BMessage to
// the window on click.
#define TOOLBAR_HEIGHT   34.0f
#define TOOLBUTTON_SIZE  28.0f
#define TOOLICON_SIZE    20.0f

class ToolButton : public BView
{
public:
   enum Glyph { GLYPH_CONNECT, GLYPH_SETTINGS, GLYPH_COLORS };

   ToolButton(BRect frame, Glyph g, uint32 what, const char * tip)
      : BView(frame, "toolButton", B_FOLLOW_LEFT | B_FOLLOW_TOP, B_WILL_DRAW)
      , _glyph(g), _what(what), _icon(NULL), _iconOff(NULL), _hover(false), _pressed(false), _connected(false)
   {
      SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
      if (tip) SetToolTip(tip);

      static const char * iconNames[] = { "toolbar_connect", "toolbar_settings", "toolbar_colors" };
      _icon = LoadToolIcon(iconNames[g]);
      // The connect toggle has a second, green variant shown while disconnected
      // (i.e. when clicking it will connect).
      if (g == GLYPH_CONNECT) _iconOff = LoadToolIcon("toolbar_connect_off");
   }
   virtual ~ToolButton() { delete _icon; delete _iconOff; }

   static BBitmap * LoadToolIcon(const char * name)
   {
      BResources * rsrc = be_app->AppResources();
      if (rsrc == NULL) return NULL;

      size_t sz;
      const void * data = rsrc->LoadResource(B_VECTOR_ICON_TYPE, name, &sz);
      if (data == NULL) return NULL;

      BBitmap * bm = new BBitmap(BRect(0, 0, TOOLICON_SIZE - 1, TOOLICON_SIZE - 1), B_RGBA32);
      if (BIconUtils::GetVectorIcon((const uint8 *)data, sz, bm) != B_OK) { delete bm; bm = NULL; }
      return bm;
   }

   // For the connect/disconnect toggle: flips glyph, tooltip and the command sent.
   void SetConnected(bool c, const char * tip)
   {
      if (c != _connected) { _connected = c; if (tip) SetToolTip(tip); Invalidate(); }
   }
   uint32 CommandFor() const
   {
      if (_glyph == GLYPH_CONNECT)
         return _connected ? ShareWindow::SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER
                           : ShareWindow::SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER;
      return _what;
   }

   virtual void MouseDown(BPoint)          { _pressed = true;  SetMouseEventMask(B_POINTER_EVENTS); Invalidate(); }
   virtual void MouseMoved(BPoint pt, uint32 code, const BMessage *)
   {
      bool in = Bounds().Contains(pt);
      if ((code == B_ENTERED_VIEW) || (code == B_INSIDE_VIEW)) { if (!_hover) { _hover = true;  Invalidate(); } }
      if ((code == B_EXITED_VIEW))                             { if (_hover)  { _hover = false; Invalidate(); } }
      if (_pressed && !in) { /* keep pressed visual only while inside */ }
   }
   virtual void MouseUp(BPoint pt)
   {
      bool wasPressed = _pressed;
      _pressed = false;
      Invalidate();
      if (wasPressed && Bounds().Contains(pt) && Window()) Window()->PostMessage(CommandFor());
   }

   virtual void Draw(BRect)
   {
      BRect b = Bounds();
      const rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
      // Hover / pressed background pill.
      if (_pressed || _hover)
      {
         SetHighColor(tint_color(base, _pressed ? B_DARKEN_2_TINT : B_DARKEN_1_TINT));
         FillRoundRect(b.InsetByCopy(2, 2), 5, 5);
      }
      rgb_color ink = ui_color(B_CONTROL_TEXT_COLOR);
      SetHighColor(ink);
      SetPenSize(2.0f);
      SetDrawingMode(B_OP_OVER);
      float cx = (b.left + b.right) / 2.0f;
      float cy = (b.top + b.bottom) / 2.0f;

      BBitmap * icon = ((_glyph == GLYPH_CONNECT)&&(_connected == false)&&(_iconOff)) ? _iconOff : _icon;
      if (icon)
      {
         SetDrawingMode(B_OP_ALPHA);
         DrawBitmap(icon, BPoint(cx - TOOLICON_SIZE / 2.0f, cy - TOOLICON_SIZE / 2.0f));
         SetDrawingMode(B_OP_COPY);
         return;
      }

      // Fallback hand-drawn glyphs, used only if the icon resource failed to load.
      switch (_glyph)
      {
         case GLYPH_CONNECT:
         {
            // Power symbol; tinted green when it will connect, red when it will disconnect.
            SetHighColor(_connected ? (rgb_color){ 190, 80, 80, 255 } : (rgb_color){ 70, 160, 90, 255 });
            float r = 6.0f;
            StrokeArc(BPoint(cx, cy + 1), r, r, 70.0f, 340.0f);
            StrokeLine(BPoint(cx, cy - 7), BPoint(cx, cy + 1));
         } break;

         case GLYPH_SETTINGS:
         {
            // Three sliders with knobs.
            float ys[3] = { cy - 5, cy, cy + 5 };
            float kx[3] = { cx + 2, cx - 3, cx + 4 };
            SetPenSize(1.5f);
            for (int i = 0; i < 3; i++)
            {
               StrokeLine(BPoint(cx - 7, ys[i]), BPoint(cx + 7, ys[i]));
               SetHighColor(base);      FillEllipse(BRect(kx[i] - 2.5f, ys[i] - 2.5f, kx[i] + 2.5f, ys[i] + 2.5f));
               SetHighColor(ink);       StrokeEllipse(BRect(kx[i] - 2.5f, ys[i] - 2.5f, kx[i] + 2.5f, ys[i] + 2.5f));
            }
         } break;

         case GLYPH_COLORS:
         {
            // Three overlapping colour swatches.
            SetDrawingMode(B_OP_ALPHA);
            struct { float dx, dy; rgb_color c; } sw[3] = {
               { -3, -2, { 210, 70, 70, 210 } },
               {  3, -2, {  70, 160, 90, 210 } },
               {  0,  3, {  70, 110, 200, 210 } },
            };
            for (int i = 0; i < 3; i++)
            {
               SetHighColor(sw[i].c);
               FillEllipse(BRect(cx + sw[i].dx - 4.5f, cy + sw[i].dy - 4.5f, cx + sw[i].dx + 4.5f, cy + sw[i].dy + 4.5f));
            }
         } break;
      }
      SetPenSize(1.0f);
      SetDrawingMode(B_OP_COPY);
   }

private:
   Glyph     _glyph;
   uint32    _what;
   BBitmap * _icon;
   BBitmap * _iconOff;   // green "will connect" variant, GLYPH_CONNECT only
   bool      _hover, _pressed, _connected;
};

// Small prompt window for "Connect to additional server": asks for the server
// address instead of silently reading the main server entry field (which users
// reasonably expect to still hold their primary server).
class AddServerWindow : public BWindow
{
public:
   AddServerWindow(const BMessenger & target, const char * initialText)
      : BWindow(BRect(0, 0, 320, 72), str(STR_ST_ADD_SERVER_TITLE), B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL, B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS)
      , _target(target)
   {
      BView * bg = new BView(Bounds(), NULL, B_FOLLOW_ALL_SIDES, 0);
      bg->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
      AddChild(bg);

      BRect b = bg->Bounds().InsetByCopy(10, 10);
      _entry = new BTextControl(BRect(b.left, b.top, b.right, b.top + 20), NULL, "Server:", initialText, NULL, B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
      _entry->SetDivider(be_plain_font->StringWidth("Server:") + 8.0f);
      bg->AddChild(_entry);

      BButton * cancel  = new BButton(BRect(b.right - 170, b.bottom - 24, b.right - 90, b.bottom), NULL, str(STR_ST_CANCEL), new BMessage(B_QUIT_REQUESTED), B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
      BButton * connect = new BButton(BRect(b.right - 80, b.bottom - 24, b.right, b.bottom), NULL, str(STR_ST_CONNECT_BTN), new BMessage('acsv'), B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
      bg->AddChild(cancel);
      bg->AddChild(connect);
      SetDefaultButton(connect);
      _entry->MakeFocus();
      CenterOnScreen();
   }

   virtual void MessageReceived(BMessage * msg)
   {
      if (msg->what == 'acsv')
      {
         if (_entry->Text()[0])
         {
            BMessage toWin(ShareWindow::SHAREWINDOW_COMMAND_CONNECT_ADDITIONAL_SERVER);
            toWin.AddString("server", _entry->Text());
            _target.SendMessage(&toWin);
         }
         PostMessage(B_QUIT_REQUESTED);
      }
      else BWindow::MessageReceived(msg);
   }

private:
   BMessenger _target;
   BTextControl * _entry;
};

// Small prompt for the header status menu's "Custom…" item: asks for an arbitrary
// presence string and applies it through the same command the status presets use.
class StatusPromptWindow : public BWindow
{
public:
   StatusPromptWindow(const BMessenger & target, const char * initialText)
      : BWindow(BRect(0, 0, 320, 72), str(STR_ST_SET_STATUS_TITLE), B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL, B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS)
      , _target(target)
   {
      BView * bg = new BView(Bounds(), NULL, B_FOLLOW_ALL_SIDES, 0);
      bg->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
      AddChild(bg);

      const char * lbl = str(STR_ST_STATUS);
      BRect b = bg->Bounds().InsetByCopy(10, 10);
      _entry = new BTextControl(BRect(b.left, b.top, b.right, b.top + 20), NULL, lbl, initialText, NULL, B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
      _entry->SetDivider(be_plain_font->StringWidth(lbl) + 8.0f);
      bg->AddChild(_entry);

      BButton * cancel = new BButton(BRect(b.right - 170, b.bottom - 24, b.right - 90, b.bottom), NULL, str(STR_ST_CANCEL), new BMessage(B_QUIT_REQUESTED), B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
      BButton * ok     = new BButton(BRect(b.right - 80, b.bottom - 24, b.right, b.bottom), NULL, str(STR_ST_OK), new BMessage('ssta'), B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
      bg->AddChild(cancel);
      bg->AddChild(ok);
      SetDefaultButton(ok);
      _entry->MakeFocus();
      CenterOnScreen();
   }

   virtual void MessageReceived(BMessage * msg)
   {
      if (msg->what == 'ssta')
      {
         if (_entry->Text()[0])
         {
            BMessage toWin(ShareWindow::SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS);
            toWin.AddString("userstatus", _entry->Text());
            _target.SendMessage(&toWin);
         }
         PostMessage(B_QUIT_REQUESTED);
      }
      else BWindow::MessageReceived(msg);
   }

private:
   BMessenger _target;
   BTextControl * _entry;
};

static int g_servertest = 0;

static String RemoveSpecialQueryChars(const String & localString)
{
   String s = localString;
   s.Replace(' ', '?');
   s.Replace('@', '?');
   s.Replace('/', '?');
   s.Replace(',', '?');
   return s;
}

class ResultsView : public ColumnListView
{
public:
   ResultsView(uint32 replyWhat, BRect Frame, CLVContainerView** ContainerView, const char* Name = NULL, uint32 ResizingMode = B_FOLLOW_LEFT | B_FOLLOW_TOP, uint32 flags = B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE, list_view_type Type = B_SINGLE_SELECTION_LIST, bool hierarchical = false, bool horizontal = true, bool vertical = true, bool scroll_view_corner = true, border_style border = B_NO_BORDER, const BFont* LabelFont = be_plain_font) : ColumnListView(Frame, ContainerView, Name, ResizingMode, flags, Type, hierarchical, horizontal, vertical, scroll_view_corner, border, LabelFont), _replyWhat(replyWhat)
   {
#if SAVE_BEOS
      _sbe = NULL;
      BResources * rsrc = be_app->AppResources();
      if (rsrc)
      {
         size_t bitSize;
         const void * bits = rsrc->LoadResource('PNG ', "beshare_320x200.png", &bitSize);
         if (bits)
         {
            BMemoryIO mio(bits, bitSize);
             _sbe = BTranslationUtils::GetBitmap(&mio);
         }
      }
#endif
   }

   virtual ~ResultsView()
   {
#if SAVE_BEOS
      delete _sbe;
#endif
   }

   virtual void MouseDown(BPoint where)
   {
      BPoint pt;
      uint32 buttons;

      GetMouse(&pt, &buttons);
      if (buttons & B_SECONDARY_MOUSE_BUTTON) 
      {
         int numPages = ((ShareWindow*)Window())->GetNumResultsPages();
         if (numPages > 1)
         {
            int currentPage = ((ShareWindow*)Window())->GetCurrentResultsPage();
            BPopUpMenu * popup = new BPopUpMenu((const char *)NULL);
            for (int i=0; i<numPages; i++)
            {
               char temp[128];
               sprintf(temp, "%s %i", str(STR_SWITCH_TO_PAGE), i+1);
               BMessage * msg = new BMessage(_replyWhat);
               msg->AddInt32("page", i);
               BMenuItem * mi = new BMenuItem(temp, msg);
               mi->SetEnabled(i != currentPage);
               popup->AddItem(mi);
            }
            ConvertToScreen(&pt);
            BMenuItem * result = popup->Go(pt);
            if (result) Window()->PostMessage(result->Message());
            delete popup;
            return;
         }
      }
      else ColumnListView::MouseDown(where);
   }

   bool InitiateDrag(BPoint /*point*/, int32 /*index*/, bool /*wasSelected*/)
   {
      BMessage dragMessage(B_SIMPLE_DATA);
      BMessage dragData;
      BRect rect;
      BRect bounds = Bounds();

      dragMessage.AddInt32("be:actions", B_MOVE_TARGET);
      dragMessage.AddString("be:types", B_FILE_MIME_TYPE);

      for(int i=0;;i++)
      {
         int32 selindex = CurrentSelection(i);
         if (selindex < 0) break;

         const RemoteFileItem * item = (const RemoteFileItem *)ItemAt(selindex);
         dragData.AddPointer("item", item);
         // For each item, we also add a 'URL' that fully describes the file
         // The URL is of the form:
         //     beshare://UserIP:UserPort/InstallID@BeShareServer/filename
         // The idea is that an application that understands this format will
         // first try UserIP and UserPort to set up a direct connection, and
         // if that doesn't work (because the remote user is firewalled for
         // example), can use InstallID and BeShareServer to set up a callback
         // session.  -- marco

         RemoteUserItem * owner = item->GetOwner();
         uint64 ID = owner->GetInstallID();
         char strbuf[17];
         sprintf(strbuf,"%Lx", (long long unsigned int) ID);

         String URL;
         URL << "beshare://" 
             << owner->GetHostName() << ":" << ((owner->GetFirewalled()) ? 0 : owner->GetPort())
             << "/" << strbuf << "@" << ((ShareWindow*)Window())->GetConnectedTo()
             << "/" << item->GetFileName();
         dragMessage.AddString("be:url", URL());

         BRect itemrect = ItemFrame(selindex);
         if (itemrect.Intersects(bounds))
         {
            if (itemrect.IsValid())
            {
               if (rect.IsValid()) rect = rect | itemrect;
                              else rect = itemrect;
            }
         }
      }

      // Let's also put in a BeShare-friendly link-text, in case 
      // the user drops the Message back into BeShare, again.
      {
         String ownerString, fileString, humanReadableString = "[";
         for(int j=0;;j++)
         {
            int32 selindex = CurrentSelection(j);
            if (selindex < 0) break;

            const RemoteFileItem * item = (const RemoteFileItem *)ItemAt(selindex);
            if (humanReadableString.Length() > 1) humanReadableString += ", ";
            humanReadableString += item->GetFileName();
            fileString += (fileString.Length() == 0) ? "beshare:" : ",";

            String fn(item->GetFileName());
            EscapeRegexTokens(fn);

            fileString += RemoveSpecialQueryChars(fn);
            if (ownerString.Length() > 0) ownerString += ',';
            ownerString += RemoveSpecialQueryChars(item->GetOwner()->GetSessionID());
         }
         if (fileString.Length() > 0)
         {
            if (ownerString.Length() > 0) fileString += ownerString.Prepend("@");
            dragMessage.AddString("beshare:link", fileString());

            humanReadableString += ']';
            dragMessage.AddString("beshare:desc", humanReadableString());
         }
      }

      dragMessage.AddMessage("be:originator-data", &dragData);
      if (rect.IsValid()) DragMessage(&dragMessage, rect, Window());

      return true;
   }


   // Empty-state: a muted, centered hint when there are no results, so the (large)
   // file list doesn't read as a blank white box.  The Add/Remove overrides below
   // repaint on the empty<->non-empty boundary.  (Also draws the SAVE_BEOS splash.)
   virtual void Draw(BRect ur)
   {
#if SAVE_BEOS
      if ((_sbe)&&(CountItems() == 0)) DrawBitmapAsync(_sbe, ur, ur);
#endif
      ColumnListView::Draw(ur);
      if (CountItems() == 0)
      {
         BRect b = Bounds();
         BFont f(be_plain_font); f.SetSize(f.Size() + 1.0f); SetFont(&f);
         font_height fh; f.GetHeight(&fh);
         SetHighColor(HeaderBanner::Blend(ui_color(B_LIST_ITEM_TEXT_COLOR), ui_color(B_LIST_BACKGROUND_COLOR), 0.58f));
         SetLowColor(ViewColor());
         const char * msg = str(STR_NO_FILES_TO_SHOW);
         float tw = f.StringWidth(msg);
         DrawString(msg, BPoint((b.left + b.right - tw) / 2.0f, (b.top + b.bottom) / 2.0f + (fh.ascent - fh.descent) / 2.0f));
      }
   }

   virtual bool AddItem(BListItem *item)
   {
      bool ret = ColumnListView::AddItem(item);
      if ((ret)&&(CountItems() == 1)) Invalidate();
      return ret;
   }

   virtual bool AddItem(BListItem *item, int32 atIndex)
   {
      bool ret = ColumnListView::AddItem(item, atIndex);
      if ((ret)&&(CountItems() == 1)) Invalidate();
      return ret;
   }

   virtual bool AddList(BList *newItems)
   {
      bool inv = (CountItems() == 0);
      bool ret = ColumnListView::AddList(newItems);
      if ((ret)&&(inv)) Invalidate();
      return ret;
   }

   virtual bool AddList(BList *newItems, int32 atIndex)
   {
      bool inv = (CountItems() == 0);
      bool ret = ColumnListView::AddList(newItems, atIndex);
      if ((ret)&&(inv)) Invalidate();
      return ret;
   }

   bool RemoveItem(BListItem *item)
   {
      bool ret = ColumnListView::RemoveItem(item);
      if ((ret)&&(CountItems() == 0)) Invalidate();
      return ret;
   }

   BListItem *RemoveItem(int32 index)
   {
      BListItem * ret = ColumnListView::RemoveItem(index);
      if ((ret)&&(CountItems() == 0)) Invalidate();
      return ret;
   }

   bool RemoveItems(int32 index, int32 count)
   {
      bool ret = ColumnListView::RemoveItems(index, count);
      if ((ret)&&(CountItems() == 0)) Invalidate();
      return ret;
   }

   void MakeEmpty()
   {
      bool inv = (CountItems() == 0);
      ColumnListView::MakeEmpty();
      if (inv) Invalidate();
   }

private:
   uint32 _replyWhat;

#if SAVE_BEOS
   BBitmap * _sbe;
#endif
};

class UserListView : public ColumnListView
{
public:
   UserListView(uint32 replyWhat, BRect Frame, CLVContainerView** ContainerView, const char* Name = NULL, uint32 ResizingMode = B_FOLLOW_LEFT | B_FOLLOW_TOP, uint32 flags = B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE, list_view_type Type = B_SINGLE_SELECTION_LIST, bool hierarchical = false, bool horizontal = true, bool vertical = true, bool scroll_view_corner = true, border_style border = B_NO_BORDER, const BFont* LabelFont = be_plain_font) : ColumnListView(Frame, ContainerView, Name, ResizingMode, flags, Type, hierarchical, horizontal, vertical, scroll_view_corner, border, LabelFont), _replyWhat(replyWhat) {/* empty */}

   virtual void Draw(BRect ur)
   {
      ColumnListView::Draw(ur);
      if (CountItems() == 0)
      {
         BRect b = Bounds();
         BFont f(be_plain_font); SetFont(&f);
         font_height fh; f.GetHeight(&fh);
         SetHighColor(HeaderBanner::Blend(ui_color(B_LIST_ITEM_TEXT_COLOR), ui_color(B_LIST_BACKGROUND_COLOR), 0.58f));
         const char * msg = str(STR_NO_USERS_ONLINE);
         float tw = f.StringWidth(msg);
         DrawString(msg, BPoint((b.left + b.right - tw) / 2.0f, (b.top + b.bottom) / 2.0f + (fh.ascent - fh.descent) / 2.0f));
      }
   }
   virtual bool AddItem(BListItem * item)
   {
      bool r = ColumnListView::AddItem(item);
      if (r && (CountItems() == 1)) Invalidate();
      return r;
   }
   virtual bool RemoveItem(BListItem * item)
   {
      bool r = ColumnListView::RemoveItem(item);
      if (r && (CountItems() == 0)) Invalidate();
      return r;
   }
   virtual BListItem * RemoveItem(int32 index)
   {
      BListItem * r = ColumnListView::RemoveItem(index);
      if (r && (CountItems() == 0)) Invalidate();
      return r;
   }
   virtual void MakeEmpty()
   {
      bool had = (CountItems() > 0);
      ColumnListView::MakeEmpty();
      if (had) Invalidate();
   }

   virtual void MouseDown(BPoint where)
   {
      BPoint pt;
      uint32 buttons;

      GetMouse(&pt, &buttons);
      if (buttons & B_SECONDARY_MOUSE_BUTTON) 
      {
         String handles, sessionIDs;
         if (CurrentSelection(1) < 0) Select(IndexOf(pt)); // no multiple selection? select what's under the mouse
         int32 next;
         bool truncate = false;
         bool truncated = false;
         for (int i=0; (next = CurrentSelection(i))>=0; i++)
         {
            RemoteUserItem * user = (RemoteUserItem*)ItemAt(next);
            if (i > 0) 
            {
               if (truncate == false) handles += ", ";
               sessionIDs += ", ";
            }
            if (truncate == false) handles += user->GetDisplayHandle();
            sessionIDs += user->GetSessionID();

            if ((truncate)&&(!truncated))
            {
               truncated = true;
               handles += ", ...";
            }
            if (handles.Length() > 25) truncate = true;
         }
         if (handles.Length() > 0)
         {
            BPopUpMenu * popup = new BPopUpMenu((const char *)NULL);

            String s(str(STR_CHAT_WITH));
            s += ' ';
            s += handles;
            BMenuItem * mi = new BMenuItem(s(), NULL);
            popup->AddItem(mi);

            popup->AddSeparatorItem();

            String s2(str(STR_WATCH));
            s2 += ' ';
            s2 += handles;
            BMenuItem * mi2 = new BMenuItem(s2(), NULL);
            popup->AddItem(mi2);

            ConvertToScreen(&pt);
            BMenuItem * result = popup->Go(pt);
            if (result == mi)
            {
               BMessage msg(_replyWhat);
               msg.AddString("users", sessionIDs());
               Window()->PostMessage(&msg);
            }
            else if (result == mi2)
            {
               String mi2text;
               mi2text = "/watch ";
               mi2text += sessionIDs();
               ((ShareWindow*)Looper())->SendChatText(mi2text, NULL);
            }

            delete popup;
            return;
         }
      }
      ColumnListView::MouseDown(where);
   }

private:
   uint32 _replyWhat;
};

// Any servers in this list will *always* be added to the server menu on startup.
// Most servers need not be listed here, as the auto-server-updater-thingy will
// add them at run time based on the servers.txt file it downloads
static const char * _defaultServers[] =
{
   "beshare.agmsmith.ca",      // Alexander G. M. Smith's server.  The first one is what new users connect to
   "beshare.tycomsystems.com", // Minox's server
};

// Resolve the host part of a "host" or "host:port" server string to an IPv4 address
// (network byte order), or 0 if it can't be resolved.  Used by "Connect to all known
// servers" to skip self/loopback and to avoid opening a second session to the same box
// under a different name/IP (which makes muscled drop us).  getaddrinfo() (never the
// non-thread-safe gethostbyname) so we don't race muscle's own DNS lookups.
static uint32 ResolveServerIPv4(const char * serverStr)
{
   if ((serverStr == NULL)||(serverStr[0] == '\0')) return 0;

   char host[256];
   strncpy(host, serverStr, sizeof(host)-1);
   host[sizeof(host)-1] = '\0';
   for (char * p = host; *p; p++) if ((*p == ':')||(*p == ' ')) { *p = '\0'; break; }  // drop :port / trailing junk
   if (host[0] == '\0') return 0;

   struct in_addr addr;
   if (inet_pton(AF_INET, host, &addr) == 1) return addr.s_addr;   // already a dotted quad

   struct addrinfo hints; memset(&hints, 0, sizeof(hints));
   hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
   struct addrinfo * res = NULL;
   if ((getaddrinfo(host, NULL, &hints, &res) != 0)||(res == NULL)) return 0;
   uint32 ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
   freeaddrinfo(res);
   return ip;
}

// True for a 127.0.0.0/8 loopback address (network byte order); false for 0 (unresolved),
// so an only-temporarily-unresolvable server is still attempted rather than dropped.
static bool IsLoopbackIPv4(uint32 netIP)
{
   return (netIP != 0)&&((ntohl(netIP) >> 24) == 127);
}

// Limits for the servers that others recommend, so that nobody can bother our user with them
#define MAX_PROPOSED_SERVERS_PER_USER 3
#define MAX_PROPOSED_SERVERS          20
#define MAX_SERVER_QUESTIONS          5    // until we are started again
#define MAX_DECLINED_SERVERS          200

// Any connection that hasn't transferred data in >= 5 minutes will be cut
#define MORIBUND_TIMEOUT_SECONDS (5*60)

// Window sizing constraints
#define MIN_WIDTH  308
#define MIN_HEIGHT 280
#define MAX_WIDTH  65535
#define MAX_HEIGHT 65535

// Default window position
#define WINDOW_START_X 30
#define WINDOW_START_Y 50          
#define WINDOW_START_W 775
#define WINDOW_START_H 430          

// Size constants for the non-resizable parts of the GUI
#define USER_LIST_WIDTH    125
#define STATUS_VIEW_WIDTH  750
// The old Server/Name/Status row is gone: the Server field moved onto the query
// (Ricerca) row, and Name/Status editing moved into the Settings window.  So the
// upper row now has zero height (its 0-height view still hosts the hidden
// _userNameEntry/_userStatusEntry controls, which remain the local-identity model).
#define UPPER_VIEW_HEIGHT  0.0f
#define QUERY_VIEW_HEIGHT  (fontHeight+7.0f)
#define SERVER_ENTRY_WIDTH 175.0f
#define CHAT_VIEW_HEIGHT   125
#define USER_ENTRY_WIDTH   250
#define USER_STATUS_WIDTH  250

#define SPECIAL_COLUMN_CHAR 0x01

#define FILE_NAME_COLUMN_NAME       str(STR_FILE_NAME_KEY)
#define FILE_OWNER_COLUMN_NAME      str(STR_USER_KEY)
#define FILE_SESSION_COLUMN_NAME    str(STR_SESSIONID_KEY)
#define FILE_OWNER_BANDWIDTH_NAME   str(STR_CONNECTION_KEY)
#define FILE_MODIFICATION_TIME_NAME str(STR_MODIFICATION_TIME)
#define FILE_OWNER_SERVER_NAME      "\0015Server"   // ShareColumn::ATTR_OWNERSERVER special column

#define DEFAULT_COLUMN_WIDTH 40.0f

static uint8 DefaultData[256] =
{
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x3F, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x3F, 0xFE, 0xFE, 0xFE, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x3F, 0xFE, 0xFE, 0x62, 0xFE, 0xFE, 0xFE, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0xFE, 0xFE, 0xFE, 0xB0, 0x62, 0x62, 0x62, 0xFE, 0xFE, 0xFE, 0x00, 0x00, 0xFF,
        0xFF, 0x00, 0xFE, 0xFE, 0xFE, 0xB0, 0xB0, 0x89, 0xB0, 0x62, 0x62, 0x89, 0xFE, 0xFE, 0x00, 0x00,
        0x00, 0xFE, 0xFE, 0xFD, 0xFE, 0xFE, 0xB0, 0xB0, 0xB0, 0x89, 0xB0, 0xFE, 0xFE, 0x00, 0x00, 0xB0,
        0xB0, 0x00, 0x00, 0xFD, 0xFD, 0xFD, 0xFD, 0xFD, 0xB0, 0xB0, 0xFD, 0xFD, 0x29, 0x89, 0x00, 0x00,
        0xFF, 0xB0, 0x00, 0x00, 0x00, 0xFD, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0x00, 0x89, 0x00, 0xB0, 0xB0,
        0xFF, 0xFF, 0xB0, 0x00, 0x89, 0x00, 0x00, 0xFA, 0xFA, 0xFA, 0x00, 0x00, 0x00, 0xB0, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xB0, 0x00, 0x62, 0x89, 0x00, 0xFA, 0x00, 0xB0, 0xB0, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xB0, 0x00, 0x00, 0x00, 0x00, 0xB0, 0xB0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xB0, 0x00, 0xB0, 0xFF, 0xB0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

#define LIMIT_BANDWIDTH_COMMAND 'lbcc'

/* Subclass of BListView that only clears the background area that doesn't contain items.  This reduces flicker during downloads */
class TransferListView : public BListView
{
public:
   TransferListView(BRect rect, uint32 banCommand) : BListView(rect, NULL, B_MULTIPLE_SELECTION_LIST, B_FOLLOW_ALL_SIDES, B_WILL_DRAW|B_FRAME_EVENTS|B_NAVIGABLE|B_FULL_UPDATE_ON_RESIZE), _banCommand(banCommand)
   {
      SetLowColor(B_TRANSPARENT_32_BIT);   // we'll draw in the background, thanks
      SetViewColor(B_TRANSPARENT_32_BIT);  // we'll draw in the background, thanks
   }

   virtual void MessageReceived(BMessage * msg)
   {
      BListView::MessageReceived(msg);
      BMessage downloads;
      if (msg->FindMessage("be:originator-data", &downloads) == B_NO_ERROR) 
      {
         ShareWindow * win = (ShareWindow *) Window();
         win->RequestDownloads(downloads, win->_downloadsDir, NULL);
      }
   }

   virtual void Draw(BRect ur)
   {
      BRect backgroundArea = ur;

      int numItems = CountItems();
      if (numItems > 0) backgroundArea.top = ItemFrame(CountItems()-1).bottom+1.0f;

      if (ur.Intersects(backgroundArea))
      {
         SetHighColor(((ShareWindow*)Window())->GetColor(COLOR_BORDERS));
         FillRect(backgroundArea & ur);
      }
      BListView::Draw(ur);

      if (numItems == 0)
      {
         // Muted centered hint so the empty transfer panel isn't a blank box.
         BRect b = Bounds();
         rgb_color bg = ((ShareWindow*)Window())->GetColor(COLOR_BORDERS);
         rgb_color tx = bg.IsDark() ? make_color(255, 255, 255) : make_color(0, 0, 0);
         BFont f(be_plain_font); SetFont(&f);
         font_height fh; f.GetHeight(&fh);
         SetHighColor(HeaderBanner::Blend(tx, bg, 0.5f));
         const char * msg = str(STR_NO_TRANSFERS);
         float tw = f.StringWidth(msg);
         DrawString(msg, BPoint((b.left + b.right - tw) / 2.0f, (b.top + b.bottom) / 2.0f + (fh.ascent - fh.descent) / 2.0f));
      }
   }

   virtual bool AddItem(BListItem * item)
   {
      bool r = BListView::AddItem(item);
      if (r && (CountItems() == 1)) Invalidate();
      return r;
   }
   virtual bool AddItem(BListItem * item, int32 index) {return BListView::AddItem(item, index);}
   virtual bool RemoveItem(BListItem * item)
   {
      bool r = BListView::RemoveItem(item);
      if (r && (CountItems() == 0)) Invalidate();
      return r;
   }
   virtual BListItem * RemoveItem(int32 index)
   {
      BListItem * r = BListView::RemoveItem(index);
      if (r && (CountItems() == 0)) Invalidate();
      return r;
   }
   virtual void MakeEmpty()
   {
      bool had = (CountItems() > 0);
      BListView::MakeEmpty();
      if (had) Invalidate();
   }

   virtual void MouseDown(BPoint where)
   {
      BPoint pt;
      uint32 buttons;

      GetMouse(&pt, &buttons);
      if (buttons & B_SECONDARY_MOUSE_BUTTON)
      {
         if (CurrentSelection(1) < 0) Select(IndexOf(pt)); // no multiple selection? select what's under the mouse
         if (CurrentSelection() >= 0)
         {
            ShareWindow * win = (ShareWindow *) Window();
            int idx;

            BPopUpMenu * popup = new BPopUpMenu((const char *)NULL);

            BMenuItem * moveTop = new BMenuItem(str(STR_MOVE_TO_TOP), NULL);
            popup->AddItem(moveTop);
   
            BMenuItem * moveUp = new BMenuItem(str(STR_MOVE_UP), NULL);
            popup->AddItem(moveUp);

            BMenuItem * moveDown = new BMenuItem(str(STR_MOVE_DOWN), NULL);
            popup->AddItem(moveDown);

            BMenuItem * moveBottom = new BMenuItem(str(STR_MOVE_TO_BOTTOM), NULL);
            popup->AddItem(moveBottom);

            popup->AddSeparatorItem();
 
            static const type_code OPEN_FILE   = 'OpFi';  // just for our temporary use
            static const type_code OPEN_FOLDER = 'OpFo';  // just for our temporary use

            Hashtable<uint32, bool> canBans;
            bool haltEnabled = false, resumeEnabled = false;
            for (int h=0; (idx = CurrentSelection(h)) >= 0; h++)
            {
               ShareFileTransfer * xfr = (ShareFileTransfer*)ItemAt(idx);

               if (xfr->IsUploadSession())
               {
                  uint32 rip = xfr->GetRemoteIP();
                  if (rip > 0) canBans.Put(rip, true);

                  // For uploaders, 'restart download' means 'start upload now'
                  // and 'halt download' means 'go back to queued mode'
                  if (xfr->IsWaitingOnLocal()) resumeEnabled = true;
                                          else haltEnabled = true;
               }
               else
               {
                  // For downloaders, 'restart download' means 'reconnect' if we
                  // failed, or 'force start now' if we are waiting for the local
                  // queues to free up.
                  resumeEnabled = (xfr->IsFinished()) ? (xfr->GetOriginalFileSet().GetNumItems() > 0) : xfr->IsWaitingOnLocal();
                  haltEnabled = ((xfr->IsWaitingOnLocal())||(xfr->IsWaitingOnRemote())||(xfr->IsConnected())||(xfr->IsConnecting())||(xfr->IsAccepting()));
               }
            }

            BMenuItem * haltDownload = new BMenuItem(str(STR_HALT_DOWNLOAD), NULL);
            haltDownload->SetEnabled(haltEnabled);
            popup->AddItem(haltDownload);

            BMenuItem * resumeDownload = new BMenuItem(str(STR_RESTART_DOWNLOAD), NULL);
            resumeDownload->SetEnabled(resumeEnabled);
            popup->AddItem(resumeDownload);

            BMenu * limitMenu = new BMenu(str(STR_LIMIT_BANDWIDTH));
            {
               ShareFileTransfer * xfr = (ShareFileTransfer *) ItemAt(CurrentSelection(0));
               uint32 currentLimit = xfr ? xfr->GetBandwidthLimit() : 0;
               uint32 prevVal = 0;
 
               popup->AddItem(limitMenu);
               AddLimitItem(limitMenu, 0, currentLimit, prevVal);
               AddLimitItem(limitMenu, 1, currentLimit, prevVal);
               AddLimitItem(limitMenu, 2, currentLimit, prevVal);
               AddLimitItem(limitMenu, 3, currentLimit, prevVal);
               AddLimitItem(limitMenu, 5, currentLimit, prevVal);
               AddLimitItem(limitMenu, 10, currentLimit, prevVal);
               AddLimitItem(limitMenu, 20, currentLimit, prevVal);
               AddLimitItem(limitMenu, 50, currentLimit, prevVal);
               AddLimitItem(limitMenu, 100, currentLimit, prevVal);
            }
            popup->AddSeparatorItem();

            BMenu * filesList   = new BMenu(str(STR_OPEN_FILE));
            BMenu * foldersList = new BMenu(str(STR_OPEN_FOLDER));
            {
               for (int h=0; (idx = CurrentSelection(h)) >= 0; h++)
               {
                  if (filesList->CountItems()   > 0) filesList->AddSeparatorItem();
                  if (foldersList->CountItems() > 0) foldersList->AddSeparatorItem();

                  ShareFileTransfer * xfr = (ShareFileTransfer*)ItemAt(idx);
                  AddFileItems(filesList,   OPEN_FILE,   xfr);
                  AddFileItems(foldersList, OPEN_FOLDER, xfr);
               }
            }
            popup->AddItem(filesList);
            popup->AddItem(foldersList);

            popup->AddSeparatorItem();

            BMenuItem * removeItems = new BMenuItem(str(STR_REMOVE_SELECTED), NULL);
            popup->AddItem(removeItems);

            if (canBans.GetNumItems() > 0)
            {
               popup->AddSeparatorItem();
               BMenu * banUser = new BMenu(str(STR_BAN_USER_FOR));
               popup->AddItem(banUser);

               bigtime_t minute = 60 * 1000000;
               AddBanItem(banUser, canBans, 5,  str(STR_MINUTES), minute);
               AddBanItem(banUser, canBans, 15, str(STR_MINUTES), minute);
               AddBanItem(banUser, canBans, 30, str(STR_MINUTES), minute);

               bigtime_t hour = 60 * minute;
               AddBanItem(banUser, canBans, 1,  str(STR_HOURS), hour);
               AddBanItem(banUser, canBans, 2,  str(STR_HOURS), hour);
               AddBanItem(banUser, canBans, 5,  str(STR_HOURS), hour);
               AddBanItem(banUser, canBans, 12, str(STR_HOURS), hour);

               bigtime_t day = 24 * hour;
               AddBanItem(banUser, canBans, 1,   str(STR_DAYS), day);
               AddBanItem(banUser, canBans, 2,   str(STR_DAYS), day);
               AddBanItem(banUser, canBans, 7,   str(STR_DAYS), day);
               AddBanItem(banUser, canBans, 30,  str(STR_DAYS), day);

               AddBanItem(banUser, canBans, -1,  str(STR_FOREVER), -1);
            }

            ConvertToScreen(&pt);

            BMenuItem * result = popup->Go(pt);
            BMessage * rMsg = result ? result->Message() : NULL;
            if (rMsg)
            {
               entry_ref er;
               if (rMsg->FindRef("entry", &er) == B_NO_ERROR)
               {   
                  switch(rMsg->what)
                  {
                     case OPEN_FILE:
                        be_roster->Launch(&er);
                     break;

                     case OPEN_FOLDER:
                     {
                        node_ref tempRef;
                        tempRef.device = er.device;
                        tempRef.node   = er.directory;
                        BDirectory dir(&tempRef);
                        win->OpenTrackerFolder(dir);  
                     }
                     break;
                  }
               }
            }

                 if (result == moveUp)     MoveSelectedItems(-1);
            else if (result == moveDown)   MoveSelectedItems(1);
            else if (result == moveTop)    MoveSelectedToExtreme(-1);
            else if (result == moveBottom) MoveSelectedToExtreme(1);
            else if (result == haltDownload)
            {
               for (int i=0; (idx = CurrentSelection(i)) >= 0; i++)
               {
                  ShareFileTransfer * xfr = (ShareFileTransfer *) ItemAt(idx);
                  if (xfr->IsUploadSession()) 
                  {
                     if (xfr->IsWaitingOnLocal() == false) xfr->RequeueTransfer();
                     xfr->SetBeginTransferEnabled(false);
                  }
                  else xfr->AbortSession(true, true);
               }
               win->DequeueTransferSessions();
            }
            else if (result == resumeDownload)
            {
               for (int i=0; (idx = CurrentSelection(i)) >= 0; i++)
               {
                  ShareFileTransfer * xfr = (ShareFileTransfer *) ItemAt(idx);
                  if (xfr->IsUploadSession())
                  {
                     if (xfr->IsWaitingOnLocal()) 
                     {
                        if (xfr->GetBeginTransferEnabled()) xfr->BeginTransfer();
                                                       else xfr->SetBeginTransferEnabled(true);
                     }
                  }
                  else 
                  {
                     if (xfr->IsWaitingOnLocal()) xfr->BeginTransfer();
                                             else xfr->RestartSession();
                  }
               }
               win->DequeueTransferSessions();
            }
            else if (result == removeItems) Window()->PostMessage(ShareWindow::SHAREWINDOW_COMMAND_CANCEL_DOWNLOADS);
            else if (result)
            {
               BMessage * m = result->Message();
               if (m)
               {               
                       if (m->what == _banCommand) Window()->PostMessage(m);
                  else if (m->what == LIMIT_BANDWIDTH_COMMAND)
                  {
                     uint32 limit;
                     if (m->FindInt32("limit", (int32*)&limit) == B_NO_ERROR) for (int i=0; (idx = CurrentSelection(i)) >= 0; i++) ((ShareFileTransfer *) ItemAt(idx))->SetBandwidthLimit(limit);
                  }
               }
            }

            delete popup;
            Invalidate();
         }
      }
      else BListView::MouseDown(where);
   }

   void MoveSelectedItems(int delta)
   {
      // First, identify our movers by value...
      BList movers;
      {
         int idx;
         for (int i=0; (idx = CurrentSelection(i)) >= 0; i++) movers.AddItem(ItemAt(idx));
      }

      DeselectAll();

      // Now move each one...
      int numItems = CountItems();
      int numMovers = movers.CountItems();
      for (int j=(delta<0)?0:(numMovers-1); (delta<0)?(j<numMovers):(j>=0); j-=delta)
      {
         int oldIdx = IndexOf((BListItem*)movers.ItemAt(j));
         int newIdx = oldIdx+delta;
         if (newIdx >= numItems) newIdx = numItems-1;
         if (newIdx < 0) newIdx = 0;
         if ((newIdx != oldIdx)&&(oldIdx >= 0)&&(movers.IndexOf(ItemAt(newIdx))==-1)) SwapItems(oldIdx, newIdx);
      }

      // And reselect
      for (int k=0; k<numMovers; k++)
      {
         int32 idx = IndexOf((BListItem*)movers.ItemAt(k));
         if (idx >= 0) Select(idx, true);
      } 
   }

   void MoveSelectedToExtreme(int dir)
   {
      // First, Make a list of selected items and unselected items
      BList selected, unselected;
      {
         int32 numItems = CountItems();
         for (int i=0; i<numItems; i++)
         {
            BListItem * next = ItemAt(i);
            if (next->IsSelected()) selected.AddItem(next);
                               else unselected.AddItem(next);
         }
      }

      DeselectAll();
      MakeEmpty();

      if (dir > 0) 
      {
         AddList(&unselected);
         AddList(&selected);
         Select(CountItems()-selected.CountItems(), CountItems()-1);
      }
      else 
      {
         AddList(&selected); 
         AddList(&unselected);
         Select(0, selected.CountItems()-1);
      }
   }

private:
   void AddFileItems(BMenu * menu, type_code tc, const ShareFileTransfer * xfr)
   {
      ShareWindow * win = (ShareWindow *) Looper();
      HashtableIterator<String, OffsetAndPath> fiter = xfr->GetDisplayFileSet().GetIterator();
      const String * next;
      const OffsetAndPath * oap;
      while(((next = fiter.GetNextKey()) != NULL)&&((oap = fiter.GetNextValue()) != NULL))
      {
         BMenuItem * mi = new BMenuItem(next->Cstr(), new BMessage(tc));
         bool enableIt = false;
         if (xfr->IsUploadSession())
         {
            entry_ref er = win->FindSharedFile(next->Cstr());
            if (BEntry(&er).Exists()) enableIt = (mi->Message()->AddRef("entry", &er) == B_NO_ERROR);
         }
         else 
         {
            String path = oap->_path;
            if (path.Length() > 0) path += '/';
            BEntry entry(&win->_downloadsDir, (path+(*next))(), true);
            entry_ref er;
            if ((entry.Exists())&&(entry.GetRef(&er) == B_NO_ERROR)) enableIt = (mi->Message()->AddRef("entry", &er) == B_NO_ERROR);
         }
         mi->SetEnabled(enableIt);
         menu->AddItem(mi);
      }
   }

   void AddLimitItem(BMenu * addTo, uint32 transferRate, uint32 currentLimit, uint32 & prevVal)
   {
      char buf[128]; 
      if (transferRate > 0) 
      {
         sprintf(buf, "%luKB%s", (long unsigned int) transferRate, str(STR_SEC));
         char * comma = strchr(buf, ','); if (comma) *comma = '\0';
      }
      else strcpy(buf, str(STR_NO_LIMIT));

      transferRate *= 1024;  // convert into bytes
      BMessage * msg = new BMessage(LIMIT_BANDWIDTH_COMMAND);
      msg->AddInt32("limit", transferRate);

      BMenuItem * mi = new BMenuItem(buf, msg);
      if ((currentLimit == transferRate)||((prevVal < currentLimit)&&(transferRate > currentLimit))) mi->SetMarked(true);
      addTo->AddItem(mi);
      prevVal = transferRate;
   }

   void AddBanItem(BMenu * addTo, const Hashtable<uint32,bool> & canBans, int count, const char * unit, bigtime_t microsPerUnit) const
   {
      char buf[128];
      if (count > 0) sprintf(buf, "%i %s", count, unit);
                else strcpy(buf, unit);

      BMessage * msg = new BMessage(_banCommand);
      HashtableIterator<uint32,bool> iter = canBans.GetIterator();
      uint32 nextKey;
      while(iter.GetNextKey(nextKey) == B_NO_ERROR) msg->AddInt32("ip", nextKey);

      msg->AddString("durstr", buf);
      if (microsPerUnit > 0) msg->AddInt64("duration", (count >= 0) ? count*microsPerUnit : 0);

      addTo->AddItem(new BMenuItem(buf, msg));
   }

   uint32 _banCommand;
};

static const BRect defaultPrivateRect(100,300,500,475);

ShareWindow :: ShareWindow(uint64 installID, BMessage & settingsMsg, const char * connectServer) :
   ChatWindow(BRect(WINDOW_START_X,WINDOW_START_Y,WINDOW_START_X+WINDOW_START_W,WINDOW_START_Y+WINDOW_START_H),"HiShare",B_TITLED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,0L),
   _queryEnabled(false),
   _nextConnID(0),
   _connectionsMenu(NULL),
   _currentPage(0),
   _bytesShown(0LL),
   _defaultBitmap(BRect(0,0,15,15),B_COLOR_8_BIT,DefaultData,false,false),
   _maxSimultaneousUploadSessions(5),
   _maxSimultaneousUploadSessionsPerUser(2),
   _maxSimultaneousDownloadSessions(5),
   _maxSimultaneousDownloadSessionsPerUser(2),
   _uploadBandwidth(0),
   _connectionReaper(NULL),
   _language(GetDefaultLanguageForLocale()),
   _languageSet(false),
   _lastPrivateMessageTarget(""),
   _messageWasSentToPrivateChatWindow(false),
   _queryInProgressRunner(NULL),
   _radarSweep(0.0f),
   _lastInProgress(false),
   _firstUserDefinedAttribute(true),
   _enableQuitRequester(true),
   _idle(false),
   _idleTimeoutMinutes(0),
   _lastInteractionAt(system_time()),
   _awayStatus(FACTORY_DEFAULT_USER_AWAY_STATUS),
   _idleSendPending(false),
   _showServerStatus(false),
   _installID(installID),
   _acceptThread(this),
   _checkServerListThread(this),
   _numServerQuestions(0),
   _askAboutServers(true),
   _portMapper(NULL),
   _settingsStateMenu(NULL),
   _autoPortForwardEnabled(true),
   _userIntendedFirewalled(false),
   _mapperManagesFirewalled(true),
   _mapperClearedFirewalled(false),
   _hideOwnEcho(true),
   _autoDetectSpeed(false),
   _lastUlSampleBytes(0),
   _lastDlSampleBytes(0),
   _lastUlSampleTime(0),
   _measuredUploadBps(0),
   _measuredDownloadBps(0),
   _speedSampleRunner(NULL),
   _startupConnectRunner(NULL),
   _maxDownloadRate(0),
   _maxUploadRate(0),
   _doubleBufferBitmap(NULL),
   _doubleBufferView(new BView(BRect(), NULL, B_FOLLOW_ALL_SIDES, 0)),
   _totalBytesUploaded(0),
   _totalBytesDownloaded(0),
   _compressionLevel(0),
   _dequeueCount(0)
{
   const float vMargin = 5.0f;
   const float hMargin = 5.0f;

   // Add our sounds to the Sounds prefs panel, if they aren't there already
#ifdef B_BEOS_VERSION_5
   add_system_beep_event(SYSTEM_SOUND_USER_NAME_MENTIONED);
   add_system_beep_event(SYSTEM_SOUND_PRIVATE_MESSAGE_RECEIVED);
   add_system_beep_event(SYSTEM_SOUND_AUTOCOMPLETE_FAILURE);
   add_system_beep_event(SYSTEM_SOUND_DOWNLOAD_FINISHED);
   add_system_beep_event(SYSTEM_SOUND_UPLOAD_STARTED);
   add_system_beep_event(SYSTEM_SOUND_UPLOAD_FINISHED);
   add_system_beep_event(SYSTEM_SOUND_WATCHED_USER_SPEAKS);
   add_system_beep_event(SYSTEM_SOUND_PRIVATE_MESSAGE_WINDOW);
   add_system_beep_event(SYSTEM_SOUND_INACTIVE_CHAT_WINDOW_RECEIVED_TEXT);
#endif

   font_height plainFontAttrs;
   be_plain_font->GetHeight(&plainFontAttrs);
   float fontHeight = plainFontAttrs.descent+plainFontAttrs.ascent+8.0f;


   BMessenger toMe(this);

   // load colors
   {
      rgb_color colors[NUM_COLORS], defaults[NUM_COLORS];
      bool haveColors = true, haveDefaults = true;
      for (int32 i = 0; i < NUM_COLORS; i++)
      {
         if (RestoreColorFromMessage("colors", colors[i], settingsMsg, i) != B_NO_ERROR) haveColors = false;
         if (RestoreColorFromMessage("defaultcolors", defaults[i], settingsMsg, i) != B_NO_ERROR) haveDefaults = false;
      }

      bool cce;
      if (settingsMsg.FindBool("customcolors", &cce) != B_NO_ERROR) cce = true;
      if (haveColors) SetSavedColors(colors, haveDefaults ? defaults : NULL, cce);
   }

   (void) settingsMsg.FindInt32("maxdownloadrate", (int32*)&_maxDownloadRate);
   (void) settingsMsg.FindInt32("maxuploadrate",   (int32*)&_maxUploadRate);

   const char * windowTitle;
   if (settingsMsg.FindString("windowtitle", &windowTitle) == B_NO_ERROR) SetCustomWindowTitle(windowTitle);

   // BeShare now follows the Haiku system language (set in _language via
   // GetDefaultLanguageForLocale()); the old per-app "language" setting is intentionally
   // ignored so the UI language is governed system-wide, like a native Haiku app.
   SetLanguage(_language);  // always call this!
   
   float tempFloat;
   if (settingsMsg.FindFloat("fontsize", &tempFloat) == B_NO_ERROR) SetFontSize(tempFloat);

   // Recall saved window position
   BRect pos;
   if (settingsMsg.FindRect("windowpos", &pos) == B_NO_ERROR)
   {
      // check to make sure the window isn't opening off-screen
      BRect screenBounds;
      {
         BScreen s;
         screenBounds = s.Frame();
      }
      if (pos.left > screenBounds.Width()) pos.left = WINDOW_START_X;
      if (pos.top > screenBounds.Height()) pos.top = WINDOW_START_Y;

      MoveTo(pos.left, pos.top);
      ResizeTo(pos.Width(), pos.Height());
   }

   // Recall positions of private windows
   BMessage privMsg;
   for (int p=0; settingsMsg.FindMessage("privwindows", p, &privMsg) == B_NO_ERROR; p++) _privateChatInfos.AddTail(privMsg);

   const char * pat;
   if (settingsMsg.FindString("watchpattern", &pat)    == B_NO_ERROR) _watchPattern    = pat;
   if (settingsMsg.FindString("autoprivpattern", &pat) == B_NO_ERROR) _autoPrivPattern = pat;

   // Recall our "active columns" from the settings message
   BMessage columnsSubMessage;
   if (settingsMsg.FindMessage("columns", &columnsSubMessage) == B_NO_ERROR)
   {
#if B_BEOS_VERSION_DANO
      const char * name;
#else
      char * name;
#endif
      type_code type;
      int32 count;
      for (int32 i=0; (columnsSubMessage.GetInfo(B_FLOAT_TYPE, i, &name, &type, &count) == B_NO_ERROR); i++)
      {
         float width;
         if (columnsSubMessage.FindFloat(name, &width) == B_NO_ERROR) _activeAttribs.Put(name, width);
      }
   }
   else
   {
      // Put default columns here (size, name, owner, ?)
      _activeAttribs.Put(FILE_NAME_COLUMN_NAME, 330.0f);
      _activeAttribs.Put(FILE_OWNER_COLUMN_NAME, 100.0f);
      _activeAttribs.Put("beshare:File Size", 60.0f);
      _activeAttribs.Put("beshare:Info", 240.0f);   // show the file description ("Info") by default
   }

   // The directory to download files to
   (void)GetAppSubdir("downloads", _downloadsDir, true);

   // Set up our share-file server thread.  This thread is responsible for
   // accepting incoming connections from other BeShare clients and notifying
   // us so that we can start a file transfer to them.
   // Try a few "well-known" ports first, if we can't get any of them, dynamically allocate one
   {
      for (uint16 i=DEFAULT_LISTEN_PORT; i<=DEFAULT_LISTEN_PORT+LISTEN_PORT_RANGE; i++)
      {
         uint16 port = (i<DEFAULT_LISTEN_PORT+LISTEN_PORT_RANGE)?i:0; 
         if ((_acceptThread.SetPort(port) == B_NO_ERROR)&&(_acceptThread.StartInternalThread() == B_NO_ERROR)) break;  // okay to go!
      }
   }

   // Recall any aliases
   const char * aliasName;
   const char * aliasValue;
   for (int i=0; ((settingsMsg.FindString("aliasname", i, &aliasName) == B_NO_ERROR)&&(settingsMsg.FindString("aliasvalue", i, &aliasValue) == B_NO_ERROR)); i++) _aliases.Put(aliasName, aliasValue);

   // Recall any bans we had in effect
   uint32 banIP;
   uint64 banUntil;
   for (int i=0; ((settingsMsg.FindInt32("banip", i, (int32*)&banIP) == B_NO_ERROR)&&(settingsMsg.FindInt64("banuntil", i, (int64*)&banUntil) == B_NO_ERROR)); i++) _bans.Put(banIP, banUntil);

   // set up the net client: this is what talks to the MUSCLE server for us
   (void)GetAppSubdir("shared", _shareDir, true);
   (void) AddConnection(NULL);  // the primary connection; its server name is set at connect time

   // Re-create the extra server connections from the last session (they are
   // brought online at startup only if "login on startup" is enabled).
   const char * extraServer;
   for (int32 xi=0; settingsMsg.FindString("extraserver", xi, &extraServer) == B_NO_ERROR; xi++) (void) AddConnection(extraServer);

   SetSizeLimits(MIN_WIDTH, MAX_WIDTH, MIN_HEIGHT, MAX_HEIGHT);

   _menuBar = new BMenuBar(BRect(), "Menu Bar");

   BMenu * fileMenu = new BMenu(str(STR_FILE));
   fileMenu->AddItem(_connectMenuItem = new BMenuItem(str(STR_CONNECT_TO_SERVER), new BMessage(SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER), shortcut(SHORTCUT_CONNECT)));
   fileMenu->AddItem(_disconnectMenuItem = new BMenuItem(str(STR_DISCONNECT), new BMessage(SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER), shortcut(SHORTCUT_DISCONNECT), B_SHIFT_KEY));
   String addServerLabel = str(STR_CONNECT_ADDITIONAL_SERVER); addServerLabel += B_UTF8_ELLIPSIS;
   fileMenu->AddItem(new BMenuItem(addServerLabel(), new BMessage(SHAREWINDOW_COMMAND_CONNECT_ADDITIONAL_SERVER)));
   fileMenu->AddItem(new BMenuItem(str(STR_CONNECT_ALL_SERVERS), new BMessage(SHAREWINDOW_COMMAND_CONNECT_ALL_SERVERS)));
   fileMenu->AddItem(_connectionsMenu = new BMenu(str(STR_CONNECTIONS)));
   fileMenu->AddItem(new BSeparatorItem);

   fileMenu->AddItem(new BMenuItem(str(STR_OPEN_SHARED_FOLDER), new BMessage(SHAREWINDOW_COMMAND_OPEN_SHARED_FOLDER), shortcut(SHORTCUT_OPEN_SHARED_FOLDER)));
   fileMenu->AddItem(new BMenuItem(str(STR_OPEN_DOWNLOADS_FOLDER), new BMessage(SHAREWINDOW_COMMAND_OPEN_DOWNLOADS_FOLDER), shortcut(SHORTCUT_OPEN_DOWNLOADS_FOLDER)));
   fileMenu->AddItem(new BMenuItem(str(STR_OPEN_LOGS_FOLDER), new BMessage(SHAREWINDOW_COMMAND_OPEN_LOGS_FOLDER), shortcut(SHORTCUT_OPEN_LOGS_FOLDER)));
   fileMenu->AddItem(new BSeparatorItem);


   fileMenu->AddItem(new BMenuItem(str(STR_OPEN_PRIVATE_CHAT_WINDOW), new BMessage(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW), shortcut(SHORTCUT_OPEN_PRIVATE_CHAT_WINDOW)));          

   fileMenu->AddItem(new BMenuItem(str(STR_CLEAR_CHAT_LOG), new BMessage(SHAREWINDOW_COMMAND_CLEAR_CHAT_LOG), shortcut(SHORTCUT_CLEAR_CHAT_LOG)));
   fileMenu->AddItem(new BMenuItem(str(STR_RESET_LAYOUT), new BMessage(SHAREWINDOW_COMMAND_RESET_LAYOUT), shortcut(SHORTCUT_RESET_LAYOUT)));
   fileMenu->AddItem(new BSeparatorItem);
   fileMenu->AddItem(new BMenuItem(str(STR_ABOUT_BESHARE), new BMessage(SHAREWINDOW_COMMAND_ABOUT), 0));
   // (the quick-access toggles, "Settings..." and Quit are appended to fileMenu further down,
   //  after their state items have been created, so they end up grouped at the bottom.)
   _menuBar->AddItem(fileMenu);

   _attribMenu = new BMenu(str(STR_ATTRIBUTES));
   _menuBar->AddItem(_attribMenu);

   // Add save/restore presets submenus to attributes menu
   {
      for (uint32 pr=0; pr<ARRAYITEMS(_attribPresets); pr++) if (settingsMsg.FindMessage("attributepresets", pr, &_attribPresets[pr]) != B_NO_ERROR) _attribPresets[pr].what = 0;
      BMenu * savePresets = new BMenu(str(STR_SAVE_PRESET));
      BMenu * restorePresets = new BMenu(str(STR_RESTORE_PRESET));
      for (uint32 ps=1; ps<1+ARRAYITEMS(_attribPresets); ps++)
      {
         int which = ps % ARRAYITEMS(_attribPresets);
         savePresets->AddItem(CreatePresetItem(SHAREWINDOW_COMMAND_SAVE_ATTRIBUTE_PRESET, which, true, true));
         restorePresets->AddItem(_restorePresets[which] = CreatePresetItem(SHAREWINDOW_COMMAND_RESTORE_ATTRIBUTE_PRESET, which, (_attribPresets[which].what > 0), false));
      }
      _attribMenu->AddItem(savePresets);
      _attribMenu->AddItem(restorePresets);
      _attribMenu->AddSeparatorItem();
   }

   // The settings toggle/state items still live in this menu so all the existing command
   // handlers and IsMarked() readers keep working, but the menu is NOT added to the menu
   // bar -- the visible UI is now the categorised Settings window (File -> Settings...).
   // A few frequently-used toggles are surfaced in the File menu below instead.
   BMenu * settingsMenu = new BMenu(str(STR_SETTINGS));
   _settingsStateMenu = settingsMenu;

   bool fw;
   if ((settingsMsg.FindBool("firewalled", &fw) == B_NO_ERROR)&&(fw)) NetClient()->SetFirewalled(true);
   _userIntendedFirewalled = NetClient()->GetFirewalled();  // remember the user's own preference

   bool hoe;
   if (settingsMsg.FindBool("hideownecho", &hoe) == B_NO_ERROR) _hideOwnEcho = hoe;  // else keep the default (on)

   {
      bool ask;
      if (settingsMsg.FindBool("askaboutservers", &ask) == B_NO_ERROR) _askAboutServers = ask;  // else keep the default (on)

      const char * s;
      for (int32 i=0; settingsMsg.FindString("recommendedserver", i, &s) == B_NO_ERROR; i++) (void) _recommendedServers.AddTail(s);
      for (int32 i=0; settingsMsg.FindString("declinedserver",    i, &s) == B_NO_ERROR; i++) (void) _declinedServers.AddTail(s);
   }

   bool ads;
   if (settingsMsg.FindBool("autodetectspeed", &ads) == B_NO_ERROR) _autoDetectSpeed = ads;  // else keep the default (off)

   settingsMenu->AddItem(MakeLimitSubmenu(settingsMsg, SHAREWINDOW_COMMAND_SET_UPLOAD_LIMIT, str(STR_MAX_SIMULTANEOUS_UPLOADS), "uploads", _maxSimultaneousUploadSessions));
   settingsMenu->AddItem(MakeLimitSubmenu(settingsMsg, SHAREWINDOW_COMMAND_SET_UPLOAD_PER_USER_LIMIT, str(STR_MAX_SIMULTANEOUS_UPLOADS_PER_USER), "uploadsperuser", _maxSimultaneousUploadSessionsPerUser));
   settingsMenu->AddItem(MakeLimitSubmenu(settingsMsg, SHAREWINDOW_COMMAND_SET_DOWNLOAD_LIMIT, str(STR_MAX_SIMULTANEOUS_DOWNLOADS), "downloads", _maxSimultaneousDownloadSessions));
   settingsMenu->AddItem(MakeLimitSubmenu(settingsMsg, SHAREWINDOW_COMMAND_SET_DOWNLOAD_PER_USER_LIMIT, str(STR_MAX_SIMULTANEOUS_DOWNLOADS_PER_USER), "downloadsperuser", _maxSimultaneousDownloadSessionsPerUser));

   BMenu * bMenu = new BMenu(str(STR_UPLOAD_BANDWIDTH));
   bMenu->SetRadioMode(true);
   settingsMenu->AddItem(bMenu);

   int32 bw;
   if (settingsMsg.FindInt32("bandwidth", &bw) == B_NO_ERROR) _uploadBandwidth = bw;
   AddBandwidthOption(bMenu, "300 baud",           75);
   AddBandwidthOption(bMenu, "14.4 kbps",       14400);
   AddBandwidthOption(bMenu, "28.8 kbps",       28800);
   AddBandwidthOption(bMenu, "33.6 kbps",       33600);
   AddBandwidthOption(bMenu, "57.6 kbps",       57600);
   AddBandwidthOption(bMenu, "ISDN-64k",        64000);
   AddBandwidthOption(bMenu, "ISDN-128k",      128000);
   AddBandwidthOption(bMenu, "DSL",            384000);
   AddBandwidthOption(bMenu, "Cable",          768000);
   AddBandwidthOption(bMenu, "T1",            1500000);
   AddBandwidthOption(bMenu, "T3",            4500000);
   AddBandwidthOption(bMenu, "OC-3",       3*51840000);
   AddBandwidthOption(bMenu, "OC-12",     12*51840000);

   bool lu;

   BMenu * filterMenus[NUM_DESTINATIONS] = {new BMenu(str(STR_DISPLAY)), new BMenu(str(STR_LOG))};
   int filterLabels[NUM_FILTERS] = {STR_TIMESTAMPS, STR_USER_EVENTS, STR_UPLOADS, STR_CHAT_NOUN, STR_PRIVATE_MESSAGES, STR_INFO_MESSAGES, STR_WARNING_MESSAGES, STR_ERROR_MESSAGES, STR_USER_NUMBER};

   _toggleFileLogging = new BMenuItem(str(STR_LOGGING_ENABLED), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_FILE_LOGGING), shortcut(SHORTCUT_TOGGLE_FILE_LOGGING));
   _toggleFileLogging->SetMarked((settingsMsg.FindBool("filelogging", &lu) == B_NO_ERROR) ? lu : false);
   filterMenus[DESTINATION_LOG_FILE]->AddItem(_toggleFileLogging);
   filterMenus[DESTINATION_LOG_FILE]->AddSeparatorItem();
 
   for (int f=0; f<NUM_DESTINATIONS; f++)
   {
      char filterSaveName[32];
      sprintf(filterSaveName, "chatfilter%i", f);

      for (int g=0; g<NUM_FILTERS; g++)
      {
         BMenuItem * mi = _filterItems[f][g] = new BMenuItem(str(filterLabels[g]), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_CHAT_FILTER));
         mi->SetMarked((settingsMsg.FindBool(filterSaveName, g, &lu) == B_NO_ERROR) ? lu : ((f != DESTINATION_DISPLAY)||(g != FILTER_TIMESTAMPS)));
         filterMenus[f]->AddItem(mi);
      }

      fileMenu->AddItem(filterMenus[f]);
   }

   // The per-app "Language" submenu has been removed: BeShare now follows the Haiku
   // system language (Preferences -> Locale) like a native app.  Translations come from
   // the Locale Kit catalog when installed, otherwise from the built-in tables, both keyed
   // to the system language.  (SHAREWINDOW_COMMAND_SELECT_LANGUAGE is now unused.)

   {
      uint32 ps;
      _pageSize = (settingsMsg.FindInt32("pagesize", (int32*)&ps) == B_NO_ERROR) ? ps : 1000;
      BMenu * pageSizeMenu = new BMenu(str(STR_RESULTS_PER_PAGE));
      pageSizeMenu->SetRadioMode(true);
      uint32 pageSizes[] = {500, 1000, 2000, 3000, 5000, 8000, 10000, 100000};
      for (size_t p=0; p<ARRAYITEMS(pageSizes); p++)
      {
         ps = pageSizes[p];
         BMessage * pmsg = new BMessage(SHAREWINDOW_COMMAND_SET_PAGE_SIZE);
         pmsg->AddInt32("pagesize", ps);
         char temp[64];
         if (ps >= 1000) sprintf(temp, "%lu,000", (long unsigned int) ps/1000);
                    else sprintf(temp, "%lu",     (long unsigned int) ps);
         BMenuItem * nextPMenu = new BMenuItem(temp, pmsg);
         if (ps == _pageSize) nextPMenu->SetMarked(true);
         pageSizeMenu->AddItem(nextPMenu);
      }
      settingsMenu->AddItem(pageSizeMenu);
   }

   {
      const char * awayStatus;
      if (settingsMsg.FindString("awaystatus", &awayStatus) == B_NO_ERROR) _awayStatus = awayStatus;

      uint32 away;
      _idleTimeoutMinutes = (settingsMsg.FindInt32("autoaway", (int32*)&away) == B_NO_ERROR) ? away : 0;
      BMenu * autoAwayMenu = new BMenu(str(STR_AUTO_AWAY));
      autoAwayMenu->SetRadioMode(true);
      uint32 awayTimes[] = {0, 2, 5, 10, 15, 20, 30, 60, 120};
      for (size_t p=0; p<ARRAYITEMS(awayTimes); p++)
      {
         away = awayTimes[p];
         BMessage * amsg = new BMessage(SHAREWINDOW_COMMAND_SET_AUTO_AWAY);
         amsg->AddInt32("autoaway", away);
         char temp[64];
         if (away > 0) sprintf(temp, "%lu %s", (long unsigned int) away, str(STR_MINUTES));
                  else strcpy(temp, str(STR_DISABLED));
         BMenuItem * nextAMenu = new BMenuItem(temp, amsg);
         if (away == _idleTimeoutMinutes) nextAMenu->SetMarked(true);
         autoAwayMenu->AddItem(nextAMenu);
      }
      settingsMenu->AddItem(autoAwayMenu);
   }

   {
      int32 compLevel;
      if (settingsMsg.FindInt32("complevel", &compLevel) == B_NO_ERROR) _compressionLevel = compLevel;

      BMenu * dataCompMenu = new BMenu(str(STR_DATA_COMPRESSION));
      dataCompMenu->SetRadioMode(true);
      const uint32 compLevels[] = {           0,       3,          6,        9};
      const int    compLabels[] = {STR_DISABLED, STR_LOW, STR_MEDIUM, STR_HIGH};
      for (size_t i=0; i<ARRAYITEMS(compLevels); i++)
      {
         BMessage * cmsg = new BMessage(SHAREWINDOW_COMMAND_SET_COMPRESSION_LEVEL);
         cmsg->AddInt32("complevel", compLevels[i]);
         BMenuItem * nextCMenu = new BMenuItem(str(compLabels[i]), cmsg);
         if (compLevels[i] == _compressionLevel) nextCMenu->SetMarked(true);
         dataCompMenu->AddItem(nextCMenu);
      }
      settingsMenu->AddItem(dataCompMenu);
   }

   const char * onLogin;
   for (int ol=0; settingsMsg.FindString("onlogin", ol, &onLogin) == B_NO_ERROR; ol++) _onLoginStrings.AddTail(onLogin);

   _fullUserQueries = new BMenuItem(str(STR_FULL_USER_QUERIES), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_FULL_USER_QUERIES), shortcut(SHORTCUT_FULL_USER_QUERIES));
   _fullUserQueries->SetMarked((settingsMsg.FindBool("fulluserqueries", &lu) == B_NO_ERROR) ? lu : true); 
   settingsMenu->AddItem(_fullUserQueries);

   // Quick-access toggle surfaced in the File menu (also editable in the Settings window).
   fileMenu->AddSeparatorItem();
   _sharingEnabled = new BMenuItem(str(STR_FILE_SHARING_ENABLED), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_FILE_SHARING_ENABLED), shortcut(SHORTCUT_FILE_SHARING_ENABLED));
   _sharingEnabled->SetMarked((settingsMsg.FindBool("filesharingenabled", &lu) != B_NO_ERROR)||(lu));
   fileMenu->AddItem(_sharingEnabled);

   _shortestUploadsFirst = new BMenuItem(str(STR_SHORTEST_UPLOADS_FIRST), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_SHORTEST_UPLOADS_FIRST));
   _shortestUploadsFirst->SetMarked((settingsMsg.FindBool("shortestfirst", &lu) == B_NO_ERROR) ? lu : true); 
   settingsMenu->AddItem(_shortestUploadsFirst);

   _autoClearCompletedDownloads = new BMenuItem(str(STR_AUTOCLEAR_COMPLETED_DOWNLOADS), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_AUTOCLEAR_COMPLETED_DOWNLOADS), 0);
   if (settingsMsg.FindBool("autoclear", &lu) == B_NO_ERROR) _autoClearCompletedDownloads->SetMarked(lu);
   settingsMenu->AddItem(_autoClearCompletedDownloads);

   _retainFilePaths = new BMenuItem(str(STR_RETAIN_FILE_PATHS), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_RETAIN_FILE_PATHS), 0);
   if (settingsMsg.FindBool("retainfilepaths", &lu) == B_NO_ERROR) _retainFilePaths->SetMarked(lu);
   settingsMenu->AddItem(_retainFilePaths);

   bool severalSenders;
   if (settingsMsg.FindBool("severalsenders", &severalSenders) != B_NO_ERROR) severalSenders = true;
   _severalSenders = new BMenuItem(str(STR_ST_SEVERAL_SENDERS), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_SEVERAL_SENDERS), 0);
   _severalSenders->SetMarked(severalSenders);
   settingsMenu->AddItem(_severalSenders);

   _loginOnStartup = new BMenuItem(str(STR_LOGIN_ON_STARTUP), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_LOGIN_ON_STARTUP), 0);
   if (settingsMsg.FindBool("loginonstartup", &lu) == B_NO_ERROR) _loginOnStartup->SetMarked(lu);
   settingsMenu->AddItem(_loginOnStartup);

   String setColorsString = str(STR_SET_COLORS); setColorsString += B_UTF8_ELLIPSIS;
   _colorItem = new BMenuItem(setColorsString(), new BMessage(SHAREWINDOW_COMMAND_SHOW_COLOR_PICKER));
   settingsMenu->AddItem(_colorItem);
   
   settingsMenu->AddItem(new BSeparatorItem);

   _autoUpdateServers = new BMenuItem(str(STR_AUTOUPDATE_SERVER_LIST), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_AUTOUPDATE_SERVER_LIST), 0);
   if (settingsMsg.FindBool("autoupdateservers", &lu) != B_NO_ERROR) lu = true;
   _autoUpdateServers->SetMarked(lu);
   settingsMenu->AddItem(_autoUpdateServers);

   _firewalled = new BMenuItem(str(STR_IM_FIREWALLED), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_FIREWALLED));

   fileMenu->AddItem(_firewalled);

   // Automatic router port forwarding (UPnP IGD / NAT-PMP).  When enabled we
   // ask the local NAT router to forward our accept port so people outside the
   // LAN can download from us without us being "firewalled".  (Literal label
   // rather than a str() token: the per-language string arrays are positional.)
   if (settingsMsg.FindBool("autoportforward", &_autoPortForwardEnabled) != B_NO_ERROR)
      _autoPortForwardEnabled = true;
   _autoPortForward = new BMenuItem(str(STR_ST_AUTO_PORT), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_AUTO_PORT_FORWARD));
   _autoPortForward->SetMarked(_autoPortForwardEnabled);
   settingsMenu->AddItem(_autoPortForward);

   // Actively test whether we are reachable from the internet (catches CGNAT/double-NAT).
   settingsMenu->AddItem(new BMenuItem(str(STR_TEST_REACHABILITY), new BMessage(SHAREWINDOW_COMMAND_TEST_REACHABILITY)));

   if (_autoPortForwardEnabled) StartPortMapper();

   // Native desktop notifications (download complete, private message, mention).
   bool showNotifications;
   if (settingsMsg.FindBool("shownotifications", &showNotifications) != B_NO_ERROR)
      showNotifications = true;
   SetNotificationsEnabled(showNotifications);
   _showNotifications = new BMenuItem(str(STR_ST_SHOW_NOTIF), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_NOTIFICATIONS));
   _showNotifications->SetMarked(showNotifications);
   settingsMenu->AddItem(_showNotifications);

   // Transfers are encrypted whenever the other side can do it (see TransferSecurity.h).
   // With this one, those that can't be encrypted are refused.
   bool requireTLS;
   if (settingsMsg.FindBool("requiretls", &requireTLS) != B_NO_ERROR) requireTLS = false;
   _requireTLS = new BMenuItem(str(STR_ST_TLS), new BMessage(SHAREWINDOW_COMMAND_TOGGLE_REQUIRE_TLS));
   _requireTLS->SetMarked(requireTLS);

   // Finish the File menu: the categorised Settings window, then Quit, at the bottom.
   fileMenu->AddItem(new BSeparatorItem);
   fileMenu->AddItem(new BMenuItem(str(STR_SETTINGS_MENU), new BMessage(SHAREWINDOW_COMMAND_OPEN_SETTINGS), ','));
   fileMenu->AddItem(new BSeparatorItem);
   fileMenu->AddItem(new BMenuItem(str(STR_QUIT), new BMessage(B_QUIT_REQUESTED), shortcut(SHORTCUT_QUIT)));

   AddChild(_menuBar);

   // Modern status header (LocalSend-style): sits between the menu bar and the
   // classic content area.  Inserting it as a sibling above contentView keeps all
   // of contentView's manual-coordinate children untouched (its Bounds still start
   // at 0,0) — we only push its top down by the banner height.
   float chromeTop = _menuBar->Bounds().Height() + 1.0f;
   _headerBanner = new HeaderBanner(BRect(0, chromeTop, Bounds().right, chromeTop + HEADER_BANNER_HEIGHT));
   AddChild(_headerBanner);

   // Quick-action buttons live INSIDE the header band, right-aligned just before the
   // status dot/label — so the global actions (Connect/Disconnect, Settings, Colours)
   // that otherwise live only in menus are one click away, with no extra toolbar row.
   // Context buttons (query/download/remove) stay where they are, next to what they act on.
   {
      const float hw   = _headerBanner->Bounds().Width();
      const float bs   = TOOLBUTTON_SIZE;
      const float by   = (HEADER_BANNER_HEIGHT - bs) / 2.0f;
      const float gap  = 4.0f;
      const float statusAreaW = 205.0f;       // reserved for the status chip + connection dot/label
      float bx = hw - statusAreaW - (3.0f*bs + 2.0f*gap);

      // Quick user-status popup (Here / Away / Custom…), drawn by the banner as a
      // flat "dot + text" chip just left of the action buttons — same visual language
      // as the connection indicator.  Items reuse the status command the old pop-up
      // used; the chip's label is kept in sync by _SetHeaderStatusLabel().
      {
         BPopUpMenu * sm = new BPopUpMenu("status", false, false);
         BMessage * hm = new BMessage(SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS); hm->AddString("userstatus", FACTORY_DEFAULT_USER_STATUS);
         BMessage * am = new BMessage(SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS); am->AddString("userstatus", FACTORY_DEFAULT_USER_AWAY_STATUS);
         sm->AddItem(new BMenuItem(FACTORY_DEFAULT_USER_STATUS, hm));
         sm->AddItem(new BMenuItem(FACTORY_DEFAULT_USER_AWAY_STATUS, am));
         sm->AddSeparatorItem();
         sm->AddItem(new BMenuItem(str(STR_ST_CUSTOM), new BMessage(SHAREWINDOW_COMMAND_PROMPT_USER_STATUS)));
         sm->SetTargetForItems(toMe);
         _headerBanner->SetStatusMenu(sm);
      }

      _connectToolButton = new ToolButton(BRect(bx, by, bx+bs, by+bs), ToolButton::GLYPH_CONNECT, 0, str(STR_ST_CONNECT_BTN));
      bx += bs + gap;
      ToolButton * bSet = new ToolButton(BRect(bx, by, bx+bs, by+bs), ToolButton::GLYPH_SETTINGS, SHAREWINDOW_COMMAND_OPEN_SETTINGS, str(STR_SETTINGS_MENU));
      bx += bs + gap;
      ToolButton * bCol = new ToolButton(BRect(bx, by, bx+bs, by+bs), ToolButton::GLYPH_COLORS, SHAREWINDOW_COMMAND_SHOW_COLOR_PICKER, str(STR_ST_COLORS_BTN));
      _connectToolButton->SetResizingMode(B_FOLLOW_RIGHT | B_FOLLOW_TOP);
      bSet->SetResizingMode(B_FOLLOW_RIGHT | B_FOLLOW_TOP);
      bCol->SetResizingMode(B_FOLLOW_RIGHT | B_FOLLOW_TOP);
      _headerBanner->AddChild(_connectToolButton);
      _headerBanner->AddChild(bSet);
      _headerBanner->AddChild(bCol);
   }
   chromeTop += HEADER_BANNER_HEIGHT + 1.0f;

   BRect contentFrame = Bounds();
   contentFrame.top = chromeTop;

   // Create group/area views (top level stuff)
   BView * contentView = new BView(contentFrame, "ContentView", B_FOLLOW_ALL_SIDES, 0);
   AddBorderView(contentView);
   AddChild(contentView);

   {
      // Fill out the upperLevel view
      BRect upperViewFrame(hMargin, 0, contentFrame.Width() - hMargin, UPPER_VIEW_HEIGHT);
      BView * upperView = new BView(upperViewFrame, "UpperView", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP, 0);
      AddBorderView(upperView);
      contentView->AddChild(upperView);

      {
         // Fill out the status view
         BRect statusViewFrame(hMargin, 0, upperView->Bounds().Width()-hMargin, upperView->Bounds().Height());
         _statusView = new BView(statusViewFrame, NULL, B_FOLLOW_LEFT_RIGHT| B_FOLLOW_TOP_BOTTOM, 0);
         AddBorderView(_statusView);
         upperView->AddChild(_statusView);
         float extraMenuWidth = _statusView->StringWidth("MMM");

         // NOTE: the Server menu/field are no longer created here — they now live on
         // the query (Ricerca) row below.  The UserName/Status controls below are kept
         // as the hidden local-identity model (edited from the Settings window); the
         // whole _statusView is hidden and takes no vertical space (UPPER_VIEW_HEIGHT==0).

         {
            // Fill out the UserName menu and text control
            float userNameMenuWidth = _statusView->StringWidth(str(STR_USER_NAME_COLON))+extraMenuWidth;
            float userNameMenuLeft = STATUS_VIEW_WIDTH-(USER_ENTRY_WIDTH+USER_STATUS_WIDTH);
            _userNameMenu = new BMenu(str(STR_USER_NAME_COLON));
            _statusView->AddChild(AddBorderView(new BMenuField(
                BRect(userNameMenuLeft,4,userNameMenuLeft+userNameMenuWidth,statusViewFrame.Height()),
                 NULL, NULL, _userNameMenu)));

            const char * un = NULL;
            const char * first = NULL;
            for (int i=0; (settingsMsg.FindString("usernamelist", i, &un) == B_NO_ERROR); i++) 
            {
               if (first == NULL) first = un;
               AddUserNameItem(un);
            }

            if (settingsMsg.FindString("username", &un) != B_NO_ERROR)
                 un = first ? first : FACTORY_DEFAULT_USER_NAME;
            // Name every connection (the primary and any extra servers restored from
            // settings were already created above), so none logs in as "binky".
            for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetLocalUserName(un);

            _userNameEntry = new BTextControl(
                BRect(userNameMenuLeft+userNameMenuWidth,6,STATUS_VIEW_WIDTH-(USER_STATUS_WIDTH+1),
                 statusViewFrame.Height()), NULL, NULL, un, new BMessage(SHAREWINDOW_COMMAND_USER_CHANGED_NAME));
            AddBorderView(_userNameEntry);
            _userNameEntry->SetTarget(toMe);
         
            _statusView->AddChild(_userNameEntry);
         }

         {
            // Fill out the UserStatus menu and text control
            String statusColon = str(STR_STATUS);
            statusColon += ':';
            float userStatusMenuWidth = _statusView->StringWidth(statusColon())+extraMenuWidth;
            float userStatusMenuLeft = hMargin+(STATUS_VIEW_WIDTH-USER_STATUS_WIDTH);
            _userStatusMenu = new BMenu(statusColon());
            _statusView->AddChild(AddBorderView(new BMenuField(
                BRect(userStatusMenuLeft,4,userStatusMenuLeft+userStatusMenuWidth,statusViewFrame.Height()),
                 NULL, NULL, _userStatusMenu)));

            const char * us = NULL;
            const char * first = NULL;
            for (int i=0; (settingsMsg.FindString("userstatuslist", i, &us) == B_NO_ERROR); i++) 
            {
               if (first == NULL) first = us;
               AddUserStatusItem(us);
            }
            if (_userStatusMenu->CountItems() == 0)
            {  
               AddUserStatusItem(FACTORY_DEFAULT_USER_STATUS);
               AddUserStatusItem(FACTORY_DEFAULT_USER_AWAY_STATUS);
            }

            if (settingsMsg.FindString("userstatus", &us) != B_NO_ERROR)
                 us = first ? first : FACTORY_DEFAULT_USER_STATUS;
            for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetLocalUserStatus(us);

            _userStatusEntry = new BTextControl(
             BRect(userStatusMenuLeft+userStatusMenuWidth,6,STATUS_VIEW_WIDTH-1,statusViewFrame.Height()),
              NULL, NULL, us, new BMessage(SHAREWINDOW_COMMAND_USER_CHANGED_STATUS));
            AddBorderView(_userStatusEntry);
            _userStatusEntry->SetTarget(toMe);
         
            _statusView->AddChild(_userStatusEntry);
         }

         // The Name/Status controls above are kept only as the local-identity model
         // (queried/updated from the Settings window and various handlers).  Hide the
         // whole row: it occupies no vertical space and is never shown to the user.
         _statusView->Hide();
      }

      // Show the current status on the header's quick-status menu.
      _SetHeaderStatusLabel(NetClient()->GetLocalUserStatus());

   }

   BRect middleFrame(2, UPPER_VIEW_HEIGHT, contentFrame.Width()-hMargin, contentFrame.Height()-CHAT_VIEW_HEIGHT);

   BRect resultsFrame(0, UPPER_VIEW_HEIGHT, middleFrame.Width()-(USER_LIST_WIDTH+hMargin), middleFrame.Height());
   BView * resultsView = new BView(resultsFrame, "IOView", B_FOLLOW_ALL_SIDES, 0);
   AddBorderView(resultsView);

   // Query/search row, laid out with the Haiku layout kit (a horizontal group): the menus,
   // fields and buttons share one baseline and height automatically, and the filename field
   // grows to fill the row on resize -- no manual per-control pixel math.  The row's own view
   // height still comes from a probe button, since the row lives inside the results view,
   // which is placed manually and isn't a layout container itself.
   float rowCtrlH;
   { BButton probe(BRect(0, 0, 1, 1), "p", "M", NULL); float pw; probe.GetPreferredSize(&pw, &rowCtrlH); }
   if (rowCtrlH < fontHeight) rowCtrlH = fontHeight;   // sanity fallback if the unattached measurement is off
   const float queryRowH = rowCtrlH + 6.0f;            // query-row view height

   {
      _queryView = new BView(BRect(0, 0, resultsFrame.Width(), queryRowH), NULL, 0, 0);
      AddBorderView(_queryView);

      // Server menu + address field.  Typing an address and pressing Enter (re)connects
      // the primary server.
      _serverMenu = new BMenu(str(STR_SERVER));
      _serverMenuField = new BMenuField((const char *)NULL, (const char *)NULL, _serverMenu);
      AddBorderView(_serverMenuField);

      const char * firstName = NULL;
      const char * sn = NULL;
      for (int i=0; (settingsMsg.FindString("serverlist", i, &sn) == B_NO_ERROR); i++)
      {
         if (firstName == NULL) firstName = sn;
         AddServerItem(sn, true, -1);
      }
      if (firstName == NULL) firstName = _defaultServers[0];   // add defaults not already listed
      for (uint32 j=0; j<ARRAYITEMS(_defaultServers); j++) AddServerItem(_defaultServers[j], true, (j==0)?0:1);
      if (settingsMsg.FindString("server", &sn) == B_NO_ERROR) firstName = sn;

      _serverEntry = new BTextControl((const char *)NULL, NULL, firstName, new BMessage(SHAREWINDOW_COMMAND_USER_CHANGED_SERVER));
      AddBorderView(_serverEntry);
      _serverEntry->SetTarget(toMe);
      _serverEntry->SetDivider(0.0f);
      _serverEntry->SetExplicitSize(BSize(SERVER_ENTRY_WIDTH, B_SIZE_UNSET));   // fixed width; the query field expands instead

      // Query menu + filename field (the filename field expands to fill the row).
      _queryMenu = new BMenu(str(STR_QUERY));
      BMenuField * queryMenuField = new BMenuField((const char *)NULL, (const char *)NULL, _queryMenu);
      AddBorderView(queryMenuField);

      const char * startupQuery;
      // Default search: Haiku software packages.  Only for fresh installs; a saved "query" wins.
      if (settingsMsg.FindString("query", &startupQuery) != B_NO_ERROR) startupQuery = "*.hpkg";
      _fileNameQueryEntry = new BTextControl((const char *)NULL, NULL, startupQuery, new BMessage(SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY));
      AddBorderView(_fileNameQueryEntry);
      _fileNameQueryEntry->SetTarget(toMe);
      _fileNameQueryEntry->SetDivider(0.0f);
      _fileNameQueryEntry->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

      const char * listQuery;   // restore any additional saved query strings into the menu
      for (int qh=1; (settingsMsg.FindString("query", qh, &listQuery) == B_NO_ERROR); qh++)
      {
         BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY);
         msg->AddString("query", listQuery);
         _queryMenu->AddItem(new BMenuItem(listQuery, msg));
      }

      // Start / Stop query buttons (always both present; only their enabled state changes).
      _enableQueryButton  = new BButton((const char *)NULL, str(STR_START_QUERY), new BMessage(SHAREWINDOW_COMMAND_ENABLE_QUERY));
      AddBorderView(_enableQueryButton);
      _disableQueryButton = new BButton((const char *)NULL, str(STR_STOP_QUERY), new BMessage(SHAREWINDOW_COMMAND_DISABLE_QUERY));
      AddBorderView(_disableQueryButton);

      BLayoutBuilder::Group<>(_queryView, B_HORIZONTAL, B_USE_SMALL_SPACING)
         .Add(_serverMenuField)
         .Add(_serverEntry)
         .Add(queryMenuField)
         .Add(_fileNameQueryEntry)
         .Add(_enableQueryButton)
         .Add(_disableQueryButton)
         .SetInsets(hMargin, 2.0f, hMargin, 2.0f);
   }

      CLVContainerView* resultsContainerView;
   _resultsView = new ResultsView(SHAREWINDOW_COMMAND_SWITCH_TO_PAGE,
     BRect(hMargin, vMargin+queryRowH, resultsView->Bounds().Width()-(B_V_SCROLL_BAR_WIDTH+2),
      resultsView->Bounds().Height()-(vMargin+fontHeight+B_H_SCROLL_BAR_HEIGHT+8)),
      &resultsContainerView, NULL,
       B_FOLLOW_ALL_SIDES, B_WILL_DRAW|B_FRAME_EVENTS|B_NAVIGABLE,B_MULTIPLE_SELECTION_LIST,
       false,true,true,true,B_FANCY_BORDER);
   AddBorderView(resultsContainerView);
   _resultsView->SetSortFunction((CLVCompareFuncPtr) CompareFunc);
   _resultsView->SetTarget(toMe);
   _resultsView->SetSelectionMessage(new BMessage(SHAREWINDOW_COMMAND_RESULT_SELECTION_CHANGED));
   _resultsView->SetInvocationMessage(new BMessage(SHAREWINDOW_COMMAND_BEGIN_DOWNLOADS));

   _resultsView->AddColumn(new CLVColumn("", 20.0f, CLV_LOCK_AT_BEGINNING | CLV_NOT_MOVABLE | CLV_NOT_RESIZABLE));

   const float pageButtonWidth = 25.0f;
   // Bottom button row: page-prev, Information, Download (fills the gap), Clear, page-next.
   // A single horizontal group lays them out with a shared height/baseline; the narrow
   // page buttons keep a fixed width and the Download button expands to fill the middle.
   BView * dlButtonView = new BView(BRect(0, 0, 10, 10), NULL, 0, 0);
   AddBorderView(dlButtonView);

   const char * infoLabel = str(STR_INFORMATION);

   _prevPageButton = new BButton((const char *)NULL, "<", new BMessage(SHAREWINDOW_COMMAND_PREVIOUS_PAGE));
   AddBorderView(_prevPageButton);
   _prevPageButton->SetExplicitSize(BSize(pageButtonWidth + 8.0f, B_SIZE_UNSET));

   _requestInfoButton = new BButton((const char *)NULL, infoLabel, new BMessage(SHAREWINDOW_COMMAND_REQUEST_INFO));
   AddBorderView(_requestInfoButton);

   _requestDownloadsButton = new BButton((const char *)NULL, str(STR_DOWNLOAD_SELECTED_FILES), new BMessage(SHAREWINDOW_COMMAND_BEGIN_DOWNLOADS));
   AddBorderView(_requestDownloadsButton);
   _requestDownloadsButton->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

   _clearFinishedDownloadsButton = new BButton((const char *)NULL, str(STR_CLEAR_FINISHED_FAILED_TRANSFERS), new BMessage(SHAREWINDOW_COMMAND_CLEAR_FINISHED_DOWNLOADS));
   AddBorderView(_clearFinishedDownloadsButton);

   _nextPageButton = new BButton((const char *)NULL, ">", new BMessage(SHAREWINDOW_COMMAND_NEXT_PAGE));
   AddBorderView(_nextPageButton);
   _nextPageButton->SetExplicitSize(BSize(pageButtonWidth + 8.0f, B_SIZE_UNSET));

   BLayoutBuilder::Group<>(dlButtonView, B_HORIZONTAL, B_USE_SMALL_SPACING)
      .Add(_prevPageButton)
      .Add(_requestInfoButton)
      .Add(_requestDownloadsButton)
      .Add(_clearFinishedDownloadsButton)
      .Add(_nextPageButton)
      .SetInsets(0, 0, 0, 0);

   // Consolidate the results panel into one vertical group: the query row and the button
   // row keep a fixed height while the results list fills the space between them.  This
   // replaces the manual top/middle/bottom BRect placement of the three sub-views.
   _queryView->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, queryRowH));
   dlButtonView->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, rowCtrlH + 6.0f));
   resultsContainerView->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
   BLayoutBuilder::Group<>(resultsView, B_VERTICAL, B_USE_SMALL_SPACING)
      .Add(_queryView)
      .Add(resultsContainerView)
      .Add(dlButtonView)
      .SetInsets(2, 2, 2, 2);

   BRect transferFrame(resultsFrame.right+hMargin, resultsFrame.top+3, middleFrame.Width()-hMargin, middleFrame.bottom-30);
   BView * transferView = new BView(transferFrame, NULL, B_FOLLOW_RIGHT | B_FOLLOW_TOP_BOTTOM, 0);
   AddBorderView(transferView);

   // Transfer panel: the transfer list (in a scroll view) fills the panel with the
   // "Remove selected" button below it, arranged by a vertical group.
   _transferList = new TransferListView(BRect(0, 0, 10, 10), SHAREWINDOW_COMMAND_BAN_USER);
   AddBorderView(_transferList);
   _transferList->SetTarget(toMe);
   _transferList->SetSelectionMessage(new BMessage(SHAREWINDOW_COMMAND_RESULT_SELECTION_CHANGED));
   _transferList->SetInvocationMessage(new BMessage(SHAREWINDOW_COMMAND_LAUNCH_TRANSFER_ITEM));
   BScrollView * transferScroll = new BScrollView(NULL, _transferList, 0, false, true, B_FANCY_BORDER);
   AddBorderView(transferScroll);

   _cancelTransfersButton = new BButton((const char *)NULL, str(STR_REMOVE_SELECTED), new BMessage(SHAREWINDOW_COMMAND_CANCEL_DOWNLOADS));
   AddBorderView(_cancelTransfersButton);

   BLayoutBuilder::Group<>(transferView, B_VERTICAL, B_USE_SMALL_SPACING)
      .Add(transferScroll)
      .Add(_cancelTransfersButton)
      .SetInsets(2, 2, 2, 2);

   _resultsTransferSplit = new SplitPane(middleFrame, resultsView, transferView, B_FOLLOW_ALL_SIDES);
   _resultsTransferSplit->SetResizeViewOne(true, true);
   AddBorderView(_resultsTransferSplit);

   BRect bottomFrame(hMargin, contentFrame.Height()+vMargin-CHAT_VIEW_HEIGHT, contentFrame.right-hMargin, contentFrame.Height()-vMargin);
   BRect chatViewFrame(0, 0, bottomFrame.Width()-(USER_LIST_WIDTH+hMargin), bottomFrame.Height());
   _chatView = new BView(chatViewFrame, NULL, B_FOLLOW_ALL_SIDES, 0);  // this will be populated by base class!
   AddBorderView(_chatView);

   CLVContainerView* userContainerView;

   _usersView = new UserListView(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW, BRect(0, 0, 100, 100),&userContainerView,NULL,B_FOLLOW_ALL_SIDES, B_WILL_DRAW|B_FRAME_EVENTS|B_NAVIGABLE,B_MULTIPLE_SELECTION_LIST,false,true,true,true,B_FANCY_BORDER);
   AddBorderView(userContainerView);

   _usersView->SetSortFunction((CLVCompareFuncPtr) UserCompareFunc);
   _usersView->SetMessage(new BMessage(SHAREWINDOW_COMMAND_SELECT_USER));
   _usersView->SetTarget(toMe);

   // The users panel is nothing but the scrolled list, so the CLV container IS the pane:
   // hand it straight to the split view.  A single-child group layout would only grant
   // the scroll view its content-sized preferred height and leave a gap below the list;
   // (the list must not start out smaller than its scroll bars and header, or the
   // difference stays as a gap beside and below it, whatever size the pane gets)
   // a BScrollView resizes its target natively when the split resizes it, filling the pane.
   _chatUsersSplit = new SplitPane(bottomFrame, _chatView, userContainerView, B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM);
   _chatUsersSplit->SetResizeViewOne(true, true);
   _chatUsersSplit->SetMinSizeOne(BPoint(100.0f, 0.0f));  // making the chat view too skinny can lock up BeShare :^P
   AddBorderView(_chatUsersSplit);

   // NOTE: this frame is in contentView-LOCAL coordinates, so the bottom must be
   // contentFrame.Height()-margin, NOT contentFrame.bottom (which is the window
   // bottom).  These coincided only while contentView started right below the menu
   // bar (~20px); with the header banner above it they differ by the banner height,
   // which otherwise pushes the chat/user-list split off the bottom edge.
   _mainSplit = new SplitPane(BRect(contentFrame.left, UPPER_VIEW_HEIGHT+1.0f, contentFrame.right, contentFrame.Height()-vMargin), _resultsTransferSplit, _chatUsersSplit, B_FOLLOW_ALL_SIDES);
   AddBorderView(_mainSplit);
   _mainSplit->SetResizeViewOne(true, true);

   // Neither pane may get narrower than its contents: the results would be drawn under
   // the divider, and the transfers could disappear altogether.  The window has to be
   // wide enough for both.
   float minWidth = MIN_WIDTH;
   {
      const float resultsMin  = resultsView->MinSize().width;
      const float transferMin = max_c(transferView->MinSize().width, be_plain_font->StringWidth("100%, 999.9KB/sec, 0:00:00")+B_V_SCROLL_BAR_WIDTH+20.0f);
      _resultsTransferSplit->SetMinSizeOne(BPoint(resultsMin+3.0f, 0.0f));
      _resultsTransferSplit->SetMinSizeTwo(BPoint(transferMin+3.0f, 0.0f));

      minWidth = max_c(minWidth, resultsMin+transferMin+_resultsTransferSplit->GetBarThickness().x+16.0f);
   }

   ResetLayout();
   RestoreSplitPane(settingsMsg, _resultsTransferSplit, "resultstransfersplit"); 
   RestoreSplitPane(settingsMsg, _chatUsersSplit, "chatuserssplit"); 
   RestoreSplitPane(settingsMsg, _mainSplit, "mainsplit"); 

   contentView->AddChild(_mainSplit);
   SetSizeLimits(minWidth, MAX_WIDTH, MIN_HEIGHT, MAX_HEIGHT);  // may widen the window, and with it the panes

   AddUserColumn(settingsMsg, STR_NAME,            0.43f, NULL, 0);
   AddUserColumn(settingsMsg, STR_STATUS,          0.33f, NULL, 0);
   AddUserColumn(settingsMsg, STR_ID,              0.24f, NULL, CLV_RIGHT_JUSTIFIED);
   AddUserColumn(settingsMsg, STR_FILES,           0.38f, NULL, CLV_RIGHT_JUSTIFIED);
   AddUserColumn(settingsMsg, STR_CONNECTION_KEY,  0.57f, str(STR_CONNECTION_KEY)+2, 0);
   AddUserColumn(settingsMsg, STR_LOAD,            0.37f, NULL, CLV_RIGHT_JUSTIFIED, "(00/00) 000%");
   AddUserColumn(settingsMsg, STR_CLIENT,          0.37f, NULL, 0);
   AddUserColumn(settingsMsg, STR_SERVER,          0.45f, "Server", CLV_HIDDEN);  // shown automatically with >1 connections

   int numColumns = _usersView->CountColumns();
   if (numColumns > 0)
   {
      {
         int32 * userDisplayOrder = new int32[numColumns];
         for (int di=0; di<numColumns; di++) if (settingsMsg.FindInt32("usercolumnsorder", di, &userDisplayOrder[di]) != B_NO_ERROR) userDisplayOrder[di] = di;
         _usersView->SetDisplayOrder(userDisplayOrder);
         delete [] userDisplayOrder;
      }
      {
         int32 * sortKeys  = new int32[numColumns];
         CLVSortMode * sortModes = new CLVSortMode[numColumns];
         int numSortKeys = 0;
         for (int di=0; (settingsMsg.FindInt32("usersortkey", di, &sortKeys[di]) == B_NO_ERROR); di++) 
         {
            int32 temp;
            sortModes[di] = (settingsMsg.FindInt32("usersortmode", di, &temp) == B_NO_ERROR) ? (CLVSortMode)temp : NoSort;
            numSortKeys++;
         }
         if (numSortKeys > 0) _usersView->SetSorting(numSortKeys, sortKeys, sortModes);
         delete [] sortKeys;
         delete [] sortModes;
      }
   }

   // Restore any downloads that were going on when we last quit, and that might even now be resuscitatable.
   {
      BMessage xfrMsg;
      for (int i=0; settingsMsg.FindMessage("transfer", i, &xfrMsg) == B_NO_ERROR; i++)
      {
         ShareFileTransfer * xfer = new ShareFileTransfer(_downloadsDir, NetClient()->GetLocalSessionID(), 0, 0, _maxDownloadRate);
         const char * xfrServer;
         ServerConnection * xfrConn = (xfrMsg.FindString("server", &xfrServer) == B_NO_ERROR) ? FindConnectionByServerName(xfrServer) : NULL;
         xfer->SetConn(xfrConn ? xfrConn : PrimaryConnection());  // fall back to the primary if the archived server isn't among our connections
         xfer->SetFromArchive(xfrMsg);
         AddHandler(xfer);
         xfer->AbortSession(true, true);  // start up already errored out but ready to restart
         _transferList->AddItem(xfer);
         _transferList->ScrollTo(0, 999999.0f);  // scroll to the bottom
      }
   }

   UpdateConnectStatus(true);
   UpdateQueryEnabledStatus();

   // Columns that we know will available for any file we can put up right away
   CreateColumn(NULL, FILE_NAME_COLUMN_NAME,       false);
   CreateColumn(NULL, "beshare:File Size",         false);
   CreateColumn(NULL, "beshare:Kind",              false);
   CreateColumn(NULL, "beshare:Info",              false);   // file description column, shown by default
   CreateColumn(NULL, FILE_OWNER_COLUMN_NAME,      false);
   CreateColumn(NULL, FILE_OWNER_BANDWIDTH_NAME,   false);
   CreateColumn(NULL, FILE_SESSION_COLUMN_NAME,    false);
   CreateColumn(NULL, FILE_OWNER_SERVER_NAME,      false);
   CreateColumn(NULL, "beshare:Modification Time", false);
   CreateColumn(NULL, "beshare:Path",              false);

   // tell the ReflowingTextView how to send us querychange messages when "beshare://" is clicked
   BMessage qMsg(SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY);
   qMsg.AddBool("activate", true);
   SetCommandURLTarget(toMe, qMsg, BMessage(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW));

   // The reaper will have us examine our transfer sessions every so
   // often, and kill any that are active-but-not-transferring-anything.
   // This prevents someone with a broken connection from piling up
   // a lot of useless/stalled requests, DOS'ing your client.
   _connectionReaper = new BMessageRunner(toMe, new BMessage(SHAREWINDOW_COMMAND_CHECK_FOR_MORIBUND_CONNECTIONS), 60*1000000LL); // check once per minute

   // Sample our upload throughput every 2s to auto-detect the advertised bandwidth.
   _speedSampleRunner = new BMessageRunner(toMe, new BMessage(SHAREWINDOW_COMMAND_SAMPLE_UPLOAD_SPEED), 2*1000000LL);

   PostMessage(SHAREWINDOW_COMMAND_PRINT_STARTUP_MESSAGES);

   if (connectServer) 
   {
      String cs = connectServer;
      int32 slashIdx = cs.IndexOf('/');
      if (slashIdx >= 0)
      {
         _queryOnConnect = cs.Substring(slashIdx+1);
         cs = cs.Substring(0, slashIdx);
      }
      _serverEntry->SetText(cs());
   }

   // Don't connect straight away: posting RECONNECT here means the looper runs it
   // before the first paint, and ReconnectToServer can briefly block the GUI thread
   // (e.g. on DNS), so the window looks frozen/blank at launch.  Instead fire a
   // one-shot timer shortly after, letting the layout draw fully and the window
   // become responsive first, then connect.
   if ((connectServer)||(_loginOnStartup->IsMarked()))
      _startupConnectRunner = new BMessageRunner(toMe, new BMessage(SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER), 250*1000LL, 1 /* one-shot */);

   UpdateServerColumnVisibility();  // extra connections may have been restored from settings
   UpdatePagingButtons();

   // Restore attribute presets
   {
      BMessage currentAttributeSettings;
      if (settingsMsg.FindMessage("currentattributesettings", &currentAttributeSettings) == B_NO_ERROR) 
      {
         BMessage cmd(SHAREWINDOW_COMMAND_RESTORE_ATTRIBUTE_PRESET);
         cmd.AddMessage("settings", &currentAttributeSettings);
         PostMessage(&cmd);
      }
   }

   // Start a thread to see if there are any new servers around
   if (_autoUpdateServers->IsMarked())
   {
      // Our own list comes first, as it can overrule the other ones
      if (StartServerListDownload(BMessenger(this), SHAREWINDOW_COMMAND_SERVER_LIST_DOWNLOADED) != B_OK) StartBeShareServerListDownload();
   }

   PostMessage(CHATWINDOW_COMMAND_UPDATE_COLORS);

   const char * tempFontString;
   if (settingsMsg.FindString("font", &tempFontString) == B_NO_ERROR) SetFont(tempFontString, false);
}


BMenuItem *
ShareWindow :: CreatePresetItem(int32 what, int32 which, bool enabled, bool shiftShortcut) const
{
   BMessage * msg = new BMessage(what);
   msg->AddInt32("which", which);

   char temp[32];
   sprintf(temp, "%li", (long int) which);
   BMenuItem * mi = new BMenuItem(temp, msg, '0'+which, shiftShortcut ? B_SHIFT_KEY : 0);
   mi->SetEnabled(enabled);
   return mi;
}

void
ShareWindow ::
AddUserColumn(const BMessage & settingsMsg, int labelID, float dw, const char * optLabel, uint32 extraFlags, const char * optMinSample)
{
   char buf[128];
   sprintf(buf, "usercolumnwidth_%i", labelID);

   const char * label = optLabel ? optLabel : str(labelID);

   float width;
   const bool haveSaved = (settingsMsg.FindFloat(buf, &width) == B_NO_ERROR);
   if (haveSaved == false) width = dw*_usersView->Bounds().Width();

   // For a fresh default, floor the width so the header is never clipped.  For a
   // column whose content is an atomic value that can't be sensibly ellipsized
   // (optMinSample, e.g. Carico/Load "(0/20) 0%"), enforce that floor even over a
   // saved width: right-justified text clips on the LEFT, chopping the leading
   // "(" rather than an unimportant tail, which just looks like a bug.
   if ((haveSaved == false)||(optMinSample))
   {
      float floorW = be_plain_font->StringWidth(label) + 22.0f;   // label + sort arrow + padding
      if (optMinSample) { float s = be_plain_font->StringWidth(optMinSample) + 12.0f; if (s > floorW) floorW = s; }
      if (width < floorW) width = floorW;
   }
   _usersView->AddColumn(new CLVColumn(label, width, CLV_SORT_KEYABLE | extraFlags));
}

void 
ShareWindow ::
SaveUserColumn(BMessage & settingsMsg, int labelID, CLVColumn * col) const
{
   char buf[128];
   sprintf(buf, "usercolumnwidth_%i", labelID);
   settingsMsg.AddFloat(buf, col->Width());
}

void
ShareWindow ::
RestoreSplitPane(const BMessage & settingsMsg, SplitPane * sp, const char * name) const
{
   BMessage temp;
   if (settingsMsg.FindMessage(name, &temp) == B_NO_ERROR) sp->SetState(&temp);
}

void
ShareWindow ::
StartBeShareServerListDownload()
{
   g_servertest = 0;
   ThreadWorkerSessionRef plainSessionRef(new ThreadWorkerSession());
   plainSessionRef()->SetGateway(AbstractMessageIOGatewayRef(new PlainTextMessageIOGateway));
   if (_checkServerListThread.StartInternalThread() == B_NO_ERROR)
   {
      if (_checkServerListThread.AddNewConnectSession(AUTO_UPDATER_SERVER, 80, plainSessionRef) != B_NO_ERROR) _checkServerListThread.ShutdownInternalThread();
   }
}

static int32 FindServer(const Queue<String> & servers, const String & name)
{
   for (uint32 i=0; i<servers.GetNumItems(); i++) if (servers[i].EqualsIgnoreCase(name)) return i;
   return -1;
}

// Returns true iff everybody has this server in the list anyway
bool
ShareWindow ::
IsServerWellKnown(const String & serverName) const
{
   for (uint32 i=0; i<ARRAYITEMS(_defaultServers); i++) if (serverName.EqualsIgnoreCase(_defaultServers[i])) return true;
   return (FindServer(_listedServers, serverName) >= 0);
}

bool
ShareWindow ::
IsServerInMenu(const char * serverName) const
{
   for (int i=_serverMenu->CountItems()-1; i>=0; i--) if (strcasecmp(_serverMenu->ItemAt(i)->Label(), serverName) == 0) return true;
   return false;
}

// Tells the other users about the servers that our user recommends.  Only the ones that we are
// connected to right now count, so that nobody keeps recommending a server that is gone.
void
ShareWindow ::
PublishRecommendedServers()
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++)
   {
      ServerConnection * to = _connections[i];
      if (to->IsConnected() == false) continue;

      Queue<String> servers;
      for (uint32 j=0; j<_connections.GetNumItems(); j++)
      {
         const ServerConnection * c = _connections[j];
         if ((c != to)&&(c->IsConnected())&&(FindServer(_recommendedServers, c->GetServerName()) >= 0)) (void) servers.AddTail(c->GetServerName());
      }
      to->Client()->SetRecommendedServers(servers);
   }
}

// Called when we hear from another user which servers he recommends
void
ShareWindow ::
ServersRecommended(ServerConnection * conn, const char * sessionID, const Queue<String> & servers)
{
   if (_askAboutServers == false) return;

   const String userKey = MakeUserKey(conn, sessionID);
   uint32 numByUser = 0;
   for (uint32 i=0; i<_proposedServersBy.GetNumItems(); i++) if (_proposedServersBy[i] == userKey) numByUser++;

   bool added = false;
   for (uint32 i=0; i<servers.GetNumItems(); i++)
   {
      if ((numByUser >= MAX_PROPOSED_SERVERS_PER_USER)||(_proposedServers.GetNumItems() >= MAX_PROPOSED_SERVERS)) break;

      const String & s = servers[i];
      if ((IsServerNameValid(s))&&(MayBePublicServer(s))&&(FindServer(_proposedServers, s) < 0)&&(s.EqualsIgnoreCase(_serverInQuestion) == false))
      {
         (void) _proposedServers.AddTail(s);
         (void) _proposedServersBy.AddTail(userKey);
         numByUser++;
         added = true;
      }
   }

   // Not at once, as we may not know yet who he is, and have just been started
   if (added)
   {
      BMessage ask(SHAREWINDOW_COMMAND_ASK_ABOUT_SERVER);
      (void) BMessageRunner::StartSending(BMessenger(this), &ask, 3*1000*1000, 1);
   }
}

// Asks our user about the next server that was recommended to him, unless there is a question open
void
ShareWindow ::
AskAboutNextServer()
{
   while((_serverInQuestion.Length() == 0)&&(_proposedServers.HasItems()))
   {
      String server, userKey;
      (void) _proposedServers.RemoveHead(server);
      (void) _proposedServersBy.RemoveHead(userKey);

      RemoteUserItem * user;
      if ((_askAboutServers == false)||(_numServerQuestions >= MAX_SERVER_QUESTIONS)||
          (IsServerInMenu(server()))||(FindServer(_declinedServers, server) >= 0)||(FindServer(_delistedServers, server) >= 0)||
          (_users.Get(userKey(), user) != B_NO_ERROR)||   // he has left already
          ((_ignorePattern.Length() > 0)&&(MatchesUserFilter(user, _ignorePattern())))) continue;

      String name(user->GetDisplayHandle());
      if (name.Length() > 60) name = name.Substring(0, 60);
      for (uint32 i=0; i<name.Length(); i++) if (((uint8)name[i]) < ' ') name[i] = ' ';   // he can't write more lines into our question
      String text(str(STR_SERVER_QUESTION));
      (void) text.Replace("%1", server);
      (void) text.Replace("%2", name);   // the last one, as a name can contain anything

      BAlert * alert = new BAlert("HiShare", text(), str(STR_SERVER_NEVER_ASK), str(STR_SERVER_DONT_ADD), str(STR_SERVER_ADD), B_WIDTH_AS_USUAL, B_INFO_ALERT);
      alert->SetFlags(alert->Flags()|B_CLOSE_ON_ESCAPE);
      alert->SetFeel(B_NORMAL_WINDOW_FEEL);   // it can wait
      alert->SetShortcut(1, B_ESCAPE);
      BMessenger alertMessenger(alert);
      if (alert->Go(new BInvoker(new BMessage(SHAREWINDOW_COMMAND_SERVER_QUESTION_ANSWERED), this)) == B_OK)
      {
         _serverInQuestion = server;
         _numServerQuestions++;

         // Who is typing when the question appears shouldn't answer it with the Return key
         if (alertMessenger.LockTarget())
         {
            alert->SetDefaultButton(NULL);
            alert->Unlock();
         }
      }
   }
}

void
ShareWindow ::
AddServerItem(const char * serverName, bool quiet, int index)
{
   if (IsServerInMenu(serverName)) return;

   BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_USER_SELECTED_SERVER);
   msg->AddString("server", serverName);
   if ((index < 0)||(index >= _serverMenu->CountItems()))  _serverMenu->AddItem(new BMenuItem(serverName, msg));
                                                      else _serverMenu->AddItem(new BMenuItem(serverName, msg), index);

   if (quiet == false)
   { 
      String serverLabel(serverName);
      if (serverLabel.Length() > 90) serverLabel = serverLabel.Substring(0,90);
      char buf[256];
      sprintf(buf, str(STR_ADDED_SERVER), serverLabel());
      LogMessage(LOG_INFORMATION_MESSAGE, buf);
   }
}

void
ShareWindow ::
AddUserNameItem(const char * un)
{
   BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_USER_SELECTED_USER_NAME);
   msg->AddString("username", un);
   _userNameMenu->AddItem(new BMenuItem(un, msg));
}
         
void
ShareWindow ::
AddUserStatusItem(const char * us)
{
   BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS);
   msg->AddString("userstatus", us);
   _userStatusMenu->AddItem(new BMenuItem(us, msg));
}

void
ShareWindow ::
StartPortMapper()
{
   if (_portMapper) return;  // already running

   // The port we serve incoming file transfers on; if we couldn't grab one
   // there is nothing to forward.
   uint16 port = _acceptThread.GetPort();
   if (port == 0)
   {
      LogMessage(LOG_WARNING_MESSAGE, str(STR_NO_PORT_TO_FORWARD));
      return;
   }

   _portMapper = new PortMapper(BMessenger(this), port);
   if (_portMapper->Start() != B_NO_ERROR)
   {
      delete _portMapper;
      _portMapper = NULL;
      LogMessage(LOG_ERROR_MESSAGE, str(STR_CANT_START_PORT_FORWARDING));
   }
}

void
ShareWindow ::
StopPortMapper()
{
   if (_portMapper)
   {
      _portMapper->Stop();  // blocks until the router mapping has been removed
      delete _portMapper;
      _portMapper = NULL;
   }
}

void
ShareWindow ::
AddDroppedRefsToShared(const BMessage * msg)
{
   // Path of our shared folder, so we can skip items that are already in it.
   BPath sharePath;
   { BEntry e; if (_shareDir.GetEntry(&e) == B_NO_ERROR) e.GetPath(&sharePath); }

   entry_ref ref;
   int32 added = 0, skipped = 0;
   for (int32 i = 0; msg->FindRef("refs", i, &ref) == B_NO_ERROR; i++)
   {
      BEntry src(&ref, false);   // keep the dropped item itself (don't traverse)
      if ((src.InitCheck() != B_NO_ERROR)||(src.Exists() == false)) continue;

      // Don't symlink something that already lives in the shared folder.
      BPath parentPath;
      { BEntry p; if (src.GetParent(&p) == B_NO_ERROR) p.GetPath(&parentPath); }
      if ((sharePath.Path())&&(parentPath.Path())&&(strcmp(parentPath.Path(), sharePath.Path()) == 0)) { skipped++; continue; }

      BPath srcPath;
      if (src.GetPath(&srcPath) != B_NO_ERROR) continue;

      // The share scanner follows symlinks, so a symlink shares the real file or
      // folder without copying it.
      status_t rc = _shareDir.CreateSymLink(ref.name, srcPath.Path(), NULL);
      if (rc == B_NO_ERROR) added++;
      else                  skipped++;   // already present, or couldn't create
   }

   if (added > 0)
   {
      char buf[128];
      if (added == 1) strlcpy(buf, str(STR_ADDED_ONE_TO_SHARED), sizeof(buf));
                 else snprintf(buf, sizeof(buf), str(STR_ADDED_TO_SHARED), (long)added);
      LogMessage(LOG_INFORMATION_MESSAGE, buf);
   }
   else if (skipped > 0) LogMessage(LOG_INFORMATION_MESSAGE, str(STR_ALREADY_SHARED));
}

void
ShareWindow ::
SetFirewalledMode(bool firewalled)
{
   if (NetClient()->GetFirewalled() == firewalled) return;  // no change

   NetClient()->SetFirewalled(firewalled);
   if (_queryEnabled)  // force query refresh so that only non-firewalled files are visible
   {
      SetQueryEnabled(false, false);
      SetQueryEnabled(true, false);
   }
   for (int i=_usersView->CountItems()-1; i>=0; i--)
   {
      RemoteUserItem * rui = (RemoteUserItem *)_usersView->ItemAt(i);
      rui->SetNumSharedFiles(rui->GetNumSharedFiles());  // force update to set/unset parens
   }
   UpdateConnectStatus(false);  // also re-marks the _firewalled menu item
}
         
void
ShareWindow ::
SaveSplitPane(BMessage & settingsMsg, const SplitPane * sp, const char * name) const
{
   BMessage state;
   sp->GetState(state);
   settingsMsg.AddMessage(name, &state);
}

ShareWindow :: ~ShareWindow()
{
   // Persist settings FIRST, before any of the network/thread teardown below: those
   // (StopPortMapper, MTT/accept thread joins) can stall on a slow or unresponsive
   // router/socket, and we don't want a stalled teardown to also cost us the user's
   // saved settings.  SaveSettings() writes to disk synchronously.
   {
      BMessage temp;
      GenerateSettingsMessage(temp);
      if (AreMessagesEqual(temp, _stateMessage) == false) ((ShareApplication*)be_app)->SaveSettings(temp);
   }

   // Don't leave the files of our helpers behind
   for (int32 i=_transferList->CountItems()-1; i>=0; i--) ((ShareFileTransfer *) _transferList->ItemAt(i))->StopHelpers();

   if (_colorPicker->Lock()) _colorPicker->Quit();

   for (uint32 i=0; i<_connections.GetNumItems(); i++) ResetAutoReconnectState(_connections[i], true);  // make sure no autoreconnect runner survives us

   StopPortMapper();  // remove our port-forwarding mapping from the router (best effort)

   StopServerThreads();
   _checkServerListThread.ShutdownInternalThread();
   _acceptThread.ShutdownInternalThread();

   delete _queryInProgressRunner;
   _queryInProgressRunner = NULL;

   delete _connectionReaper;
   _connectionReaper = NULL;

   delete _speedSampleRunner;
   _speedSampleRunner = NULL;

   delete _startupConnectRunner;
   _startupConnectRunner = NULL;

   // delete MIME infos that aren't part of our menu hierarchy (the ones in the menu will be deleted by the BMenu)
   ShareMIMEInfo * mi;
   HashtableIterator<ShareMIMEInfo *, bool> miter = _emptyMimeInfos.GetIterator();
   while(miter.GetNextKey(mi) == B_NO_ERROR) delete mi;

   // (settings were already saved at the top of this destructor)

   // Close all private chat windows
   HashtableIterator<PrivateChatWindow *, String> iter = _privateChatWindows.GetIterator();
   PrivateChatWindow * next;
   while(iter.GetNextKey(next) == B_NO_ERROR) if (next->Lock()) next->Quit();

   ClearUsers();

   // A client that disconnects calls us, and we look at all connections then, so none may be deleted before all are disconnected
   for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->DisconnectFromServer();
   for (uint32 i=0; i<_connections.GetNumItems(); i++)
   {
      RemoveHandler(_connections[i]->Client());
      delete _connections[i];
   }
   _connections.Clear();

   if (_doubleBufferBitmap)
   {
      _doubleBufferBitmap->RemoveChild(_doubleBufferView);
      delete _doubleBufferBitmap;
   }
   delete _doubleBufferView;
}

void 
ShareWindow :: 
GenerateSettingsMessage(BMessage & settingsMsg)
{
   settingsMsg.MakeEmpty();

   // Save state of all open private message windows, and close them
   HashtableIterator<PrivateChatWindow *, String> iter = _privateChatWindows.GetIterator();
   PrivateChatWindow * next;
   while(iter.GetNextKey(next) == B_NO_ERROR)
   {
      if (next->LockWithTimeout(50000) == B_NO_ERROR)   // timeout to avoid possible deadlock with priv window Lock()'ing us while it is locked!
      {
         BMessage stateMsg;
         next->SaveStateTo(stateMsg);
         next->Unlock();
         SavePrivateWindowInfo(stateMsg);
      }
   }

   // Save any active, pending, or errored-out downloads; maybe we can continue them later.
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      if ((next->GetRemoteInstallID() > 0)&&(next->IsUploadSession() == false)&&(next->IsHelper() == false)&&((next->IsFinished() == false)||(next->GetOriginalFileSet().GetNumItems() > 0)))
      {
         BMessage xfrMsg;
         next->SaveToArchive(xfrMsg);
         settingsMsg.AddMessage("transfer", &xfrMsg);      
      }
   }

   // Save attribute presets
   {
      BMessage currentAttributeSettings;
      SaveAttributesPreset(currentAttributeSettings);
      settingsMsg.AddMessage("currentattributesettings", &currentAttributeSettings);
   }

   for (uint32 pr=0; pr<ARRAYITEMS(_attribPresets); pr++) (void) settingsMsg.AddMessage("attributepresets", &_attribPresets[pr]);

   for (uint32 p=0; p<_privateChatInfos.GetNumItems(); p++) settingsMsg.AddMessage("privwindows", &_privateChatInfos[p]);

   SaveSplitPane(settingsMsg, _resultsTransferSplit, "resultstransfersplit"); 
   SaveSplitPane(settingsMsg, _chatUsersSplit, "chatuserssplit"); 
   SaveSplitPane(settingsMsg, _mainSplit, "mainsplit"); 
  
   settingsMsg.AddInt32("maxdownloadrate", _maxDownloadRate);
   settingsMsg.AddInt32("maxuploadrate",   _maxUploadRate);

   settingsMsg.AddString("windowtitle", GetCustomWindowTitle()());
   if (_languageSet) settingsMsg.AddInt32("language", _language);
   settingsMsg.AddInt32("pagesize", _pageSize);
   settingsMsg.AddInt32("autoaway", _idleTimeoutMinutes);
   settingsMsg.AddInt32("complevel", _compressionLevel);
   settingsMsg.AddString("awaystatus", _awayStatus());
   settingsMsg.AddFloat("fontsize", GetFontSize());
   settingsMsg.AddString("font", GetFont()());

   if (NetClient()->GetLocalUserName()[0]) settingsMsg.AddString("username", NetClient()->GetLocalUserName());
   if (_fileNameQueryEntry->Text()[0]) settingsMsg.AddString("query", _fileNameQueryEntry->Text());

   // Save any additional strings....
   int qmLen = _queryMenu->CountItems();
   for (int qh=0; qh<qmLen; qh++) 
   {
      const char * s; 
      const BMessage * qmsg = _queryMenu->ItemAt(qh)->Message();
      if ((qmsg)&&(qmsg->FindString("query", &s) == B_NO_ERROR)) settingsMsg.AddString("query", s);
   }

   int olLen = _onLoginStrings.GetNumItems();
   for (int ol=0; ol<olLen; ol++) settingsMsg.AddString("onlogin", _onLoginStrings.GetItemAt(ol)->Cstr());

   settingsMsg.AddString("server", _serverEntry->Text());

   // Extra (non-primary) server connections, re-created at the next startup.
   for (uint32 sc=1; sc<_connections.GetNumItems(); sc++)
      if (_connections[sc]->GetServerName().Length() > 0) settingsMsg.AddString("extraserver", _connections[sc]->GetServerName()());

   settingsMsg.AddBool("fulluserqueries", _fullUserQueries->IsMarked());
   settingsMsg.AddBool("hideownecho", _hideOwnEcho);
   settingsMsg.AddBool("askaboutservers", _askAboutServers);
   for (uint32 i=0; i<_recommendedServers.GetNumItems(); i++) settingsMsg.AddString("recommendedserver", _recommendedServers[i]());
   for (uint32 i=0; i<_declinedServers.GetNumItems();    i++) settingsMsg.AddString("declinedserver",    _declinedServers[i]());
   settingsMsg.AddBool("autodetectspeed", _autoDetectSpeed);
   settingsMsg.AddBool("shortestfirst", _shortestUploadsFirst->IsMarked());
   settingsMsg.AddBool("autoclear", _autoClearCompletedDownloads->IsMarked());
   settingsMsg.AddBool("retainfilepaths", _retainFilePaths->IsMarked());
   settingsMsg.AddBool("severalsenders", _severalSenders->IsMarked());
   settingsMsg.AddBool("loginonstartup", _loginOnStartup->IsMarked());
   settingsMsg.AddBool("autoupdateservers", _autoUpdateServers->IsMarked());
   
   settingsMsg.AddInt32("uploads", _maxSimultaneousUploadSessions);
   settingsMsg.AddInt32("downloads", _maxSimultaneousDownloadSessions);
   settingsMsg.AddInt32("uploadsperuser", _maxSimultaneousUploadSessionsPerUser);
   settingsMsg.AddInt32("downloadsperuser", _maxSimultaneousDownloadSessionsPerUser);
   settingsMsg.AddInt32("bandwidth", _uploadBandwidth);

   // Persist the user's own firewalled preference, not the mapper's temporary
   // runtime override (which is cleared while a port mapping is active).
   settingsMsg.AddBool("firewalled", _mapperClearedFirewalled ? _userIntendedFirewalled : NetClient()->GetFirewalled());
   settingsMsg.AddBool("autoportforward", _autoPortForwardEnabled);
   if (_showNotifications) settingsMsg.AddBool("shownotifications", _showNotifications->IsMarked());
   if (_requireTLS) settingsMsg.AddBool("requiretls", _requireTLS->IsMarked());
   settingsMsg.AddBool("filesharingenabled", _sharingEnabled->IsMarked());
   settingsMsg.AddBool("filelogging", _toggleFileLogging->IsMarked());

   settingsMsg.AddString("watchpattern", _watchPattern());
   settingsMsg.AddString("autoprivpattern", _autoPrivPattern());

   for (int f=0; f<NUM_DESTINATIONS; f++)
   {
      char filterSaveName[32];
      sprintf(filterSaveName, "chatfilter%i", f);
      for (int g=0; g<NUM_FILTERS; g++) settingsMsg.AddBool(filterSaveName, _filterItems[f][g]->IsMarked());
   }

   for (int i=0; i<_serverMenu->CountItems();     i++) settingsMsg.AddString("serverlist",    _serverMenu->ItemAt(i)->Label());
   for (int u=0; u<_userNameMenu->CountItems();   u++) settingsMsg.AddString("usernamelist",  _userNameMenu->ItemAt(u)->Label());
   for (int s=0; s<_userStatusMenu->CountItems(); s++) settingsMsg.AddString("userstatuslist", _userStatusMenu->ItemAt(s)->Label());

   BRect windowpos = Frame();
   settingsMsg.AddRect("windowpos", windowpos);

   BMessage columnsSubMessage;
   HashtableIterator<String, float> colIter = _activeAttribs.GetIterator();
   const String * nextString;
   while((nextString = colIter.GetNextKey()) != NULL) 
   {
      float width = *colIter.GetNextValue();  // default width in case we can't find the column itself for some reason
      float colWidth = 0.0f;

      ShareColumn * sc;
      if (_columns.Get(nextString->Cstr(), sc) == B_NO_ERROR) colWidth = sc->Width();
      columnsSubMessage.AddFloat(nextString->Cstr(), (colWidth > 0.0f) ? colWidth : width);
   }
   settingsMsg.AddMessage("columns", &columnsSubMessage);

   SaveUserColumn(settingsMsg, STR_NAME,           _usersView->ColumnAt(0));
   SaveUserColumn(settingsMsg, STR_STATUS,         _usersView->ColumnAt(1));
   SaveUserColumn(settingsMsg, STR_ID,             _usersView->ColumnAt(2));
   SaveUserColumn(settingsMsg, STR_FILES,          _usersView->ColumnAt(3));
   SaveUserColumn(settingsMsg, STR_CONNECTION_KEY, _usersView->ColumnAt(4));
   SaveUserColumn(settingsMsg, STR_LOAD,           _usersView->ColumnAt(5));
   SaveUserColumn(settingsMsg, STR_CLIENT,         _usersView->ColumnAt(6));
   SaveUserColumn(settingsMsg, STR_SERVER,         _usersView->ColumnAt(7));

   int numColumns = _usersView->CountColumns();
   if (numColumns > 0)
   {
      {
         int32 * userDisplayOrder = new int32[numColumns];
         _usersView->GetDisplayOrder(userDisplayOrder);
         for (int si=0; si<numColumns; si++) settingsMsg.AddInt32("usercolumnsorder", userDisplayOrder[si]);
         delete [] userDisplayOrder;
      }
      {
         int32 * sortKeys  = new int32[numColumns];
         CLVSortMode * sortModes = new CLVSortMode[numColumns];
         int32 numSortKeys = _usersView->GetSorting(sortKeys, sortModes);
         for (int si=0; si<numSortKeys; si++)
         {
            settingsMsg.AddInt32("usersortkey", sortKeys[si]);
            settingsMsg.AddInt32("usersortmode", (int32)sortModes[si]);
         }
         delete [] sortKeys;
         delete [] sortModes;
      }
   }

   // Save any bans we have in effect
   HashtableIterator<uint32,uint64> banIter= _bans.GetIterator();
   uint32 banIP;
   uint64 banUntil;
   while((banIter.GetNextKey(banIP) == B_NO_ERROR)&&(banIter.GetNextValue(banUntil) == B_NO_ERROR))
   {
      settingsMsg.AddInt32("banip", banIP);
      settingsMsg.AddInt64("banuntil", banUntil);
   }

   // Save any aliases
   HashtableIterator<String,String> aliasIter= _aliases.GetIterator();
   const String * nextKey;
   while((nextKey = aliasIter.GetNextKey()) != NULL)
   {
      settingsMsg.AddString("aliasname", nextKey->Cstr());
      settingsMsg.AddString("aliasvalue", aliasIter.GetNextValue()->Cstr());
   }
   
   // Save our colors
   for (int32 i = 0; i < NUM_COLORS; i++) SaveColorToMessage("colors", GetColor(i, -1), settingsMsg);
   for (int32 i = 0; i < NUM_COLORS; i++) SaveColorToMessage("defaultcolors", GetDefaultColor(i), settingsMsg);

   settingsMsg.AddBool("customcolors", GetCustomColorsEnabled());
}


void 
ShareWindow :: 
SavePrivateWindowInfo(const BMessage & msg)
{
   uint32 index;
   if (msg.FindInt32("index", (int32*)&index) == B_NO_ERROR)
   {
      BMessage blank;
      while(_privateChatInfos.GetNumItems() <= index) _privateChatInfos.AddTail(blank);
      _privateChatInfos[index] = msg;
   }
}

void
ShareWindow ::
ClearUsers()
{
   ClearResults();             // no users means no files available
   _usersView->MakeEmpty();    // for efficiency
   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * next;
   while(iter.GetNextValue(next) == B_NO_ERROR) delete next;
   _users.Clear();

   BMessage msg(PrivateChatWindow::PRIVATE_WINDOW_REMOVE_USER);
   SendToPrivateChatWindows(msg, NULL);
}

#if NOT_NEEDED_I_THINK
// Hash function that just uses the pointer value as a hash value
static uint32 RemoteUserItemPointerHash(RemoteUserItem * const & ptr);
static uint32 RemoteUserItemPointerHash(RemoteUserItem * const & ptr)
{
   return (uint32)ptr;
}
#endif

BMenu *
ShareWindow ::
MakeLimitSubmenu(const BMessage & settingsMsg, uint32 code, const char * label, const char * fieldName, uint32 & var)
{
   BMenu * qMenu = new BMenu(label);
   qMenu->SetRadioMode(true);

   int32 limit = var;
   if (settingsMsg.FindInt32(fieldName, &limit) == B_NO_ERROR) var = limit;

   uint32 limits[] = {1, 2, 3, 4, 5, 10, 20, NO_FILE_LIMIT};
   for (uint32 i=0; i<ARRAYITEMS(limits); i++)
   {
      char temp[80];
      if (i < ARRAYITEMS(limits)-1) sprintf(temp, "%lu", (long unsigned int) limits[i]);
                               else strncpy(temp, str(STR_NO_LIMIT), sizeof(temp));
      BMessage * msg = new BMessage(code);
      msg->AddInt32("num", limits[i]);
      BMenuItem * item = new BMenuItem(temp, msg);
      if (limits[i] == (uint32) var) item->SetMarked(true);
      qMenu->AddItem(item);
   }
   return qMenu;
}

void
ShareWindow ::
AddBandwidthOption(BMenu * bMenu, const char * label, int32 bps)
{
   BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_SET_ADVERTISED_BANDWIDTH);
   msg->AddInt32("bps", bps);
   msg->AddString("label", label);
   BMenuItem * item = new BMenuItem(label, msg);
   if (bps == (int) _uploadBandwidth) 
   {
      item->SetMarked(true);
      NetClient()->SetUploadBandwidth(label, bps);
   }
   bMenu->AddItem(item);
}

// Advertise the passively-measured upload rate as our bandwidth on every connection.
void
ShareWindow ::
_ApplyMeasuredUploadSpeed()
{
   if (_measuredUploadBps == 0) return;
   char rate[24]; GetByteSizeString(_measuredUploadBps / 8, rate);   // bytes/sec, e.g. "2.4 MB"
   char label[40]; snprintf(label, sizeof(label), "~%s/s", rate);    // -> "~2.4 MB/s"
   for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetUploadBandwidth(label, _measuredUploadBps);
}

uint64
ShareWindow ::
IPBanTimeLeft(uint32 ip)
{
   uint64 now = real_time_clock_usecs();

   // First, purge any IP bans that have timed out
   {
      uint32 ip;
      uint64 time;
      HashtableIterator<uint32, uint64> iter = _bans.GetIterator();
      while((iter.GetNextKey(ip) == B_NO_ERROR)&&(iter.GetNextValue(time) == B_NO_ERROR)) if (time <= now) _bans.Remove(ip);
   }
   
   uint64 * banTime = _bans.Get(ip);
   return banTime ? ((*banTime == (uint64)-1) ? (uint64)-1 : *banTime-now) : 0;
}

uint32
ShareWindow ::
ParseRemoteIP(const char * hn) const
{
   uint32 rip = 0;
   StringTokenizer tok(hn, ".");
   for (int i=3; i>=0; i--)
   {
      const char * nextQuad = tok.GetNextToken();
      if (nextQuad) rip |= (((uint32)atoi(nextQuad)) << i*8);
   }
   return rip;
}

void 
ShareWindow ::
TransferCallbackRejected(const char * from, uint64 timeLeft)
{
   uint32 numItems = _transferList->CountItems();
   for (uint32 j=0; j<numItems; j++)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(j);
      if ((strcmp(next->GetRemoteSessionID(), from) == 0)&&(next->IsUploadSession() == false)&&(next->IsConnected() == false)) next->TransferCallbackRejected(timeLeft);
   }
}

void
ShareWindow ::
ConnectBackRequestReceived(ServerConnection * conn, const char * targetSessionID, uint16 port, const MessageRef & optBase)
{
   ShareNetClient * nc = conn ? conn->Client() : NetClient();
   if (_sharingEnabled->IsMarked())
   {
      RemoteUserItem * target;
      if ((_users.Get(MakeUserKey(conn, targetSessionID)(), target) == B_NO_ERROR)&&(target->GetFirewalled() == false))
      {
         // Check the IP address to make sure it's not banned
         uint32 rip = ParseRemoteIP(target->GetHostName());

         uint64 banTimeLeft = IPBanTimeLeft(rip);
         if (banTimeLeft > 0)
         {
            MessageRef banRef = MakeBannedMessage(banTimeLeft, optBase);
            if ((nc)&&(banRef())&&
                (banRef()->AddString(PR_NAME_SESSION, "") == B_NO_ERROR)&&
                (banRef()->AddString(PR_NAME_KEYS, String("/*/")+targetSessionID) == B_NO_ERROR)) nc->SendMessageToSessions(banRef, true);
         }
         else
         {
            ShareFileTransfer * xfer = new ShareFileTransfer(_shareDir, nc ? nc->GetLocalSessionID() : "", target->GetInstallID(), 0, _maxUploadRate);
            xfer->SetConn(conn);
            AddHandler(xfer);

            xfer->SetRequireEncryption(_requireTLS->IsMarked());

            if (xfer->InitConnectSession(target->GetHostName(), port, rip, target->GetSessionID()) == B_NO_ERROR)
            {
               _transferList->AddItem(xfer);
            }
            else
            {
               RemoveHandler(xfer);
               delete xfer;
            }
            DequeueTransferSessions();
         }
      }
   }
}

void 
ShareWindow ::
RequestDownloads(const BMessage & filelistMsg, const BDirectory & downloadDir, BPoint *droppoint)
{
   // First, collate the files by remote user.  We do this so that we only have to
   // make one TCP connection to each remote host, and download all files that are
   // to come from him one at a time over that.  It's more efficient than connecting
   // to him several times in parallel.
   Hashtable<RemoteUserItem *, ShareFileTransfer *> newTransferSessions;
   RemoteFileItem * item;
   for (int32 i=0; (filelistMsg.FindPointer("item", i, (void **)&item) == B_NO_ERROR); i++)
   {
      if(_resultsView->HasItem(item))
      {
         RemoteUserItem * owner = item->GetOwner();
         if ((owner->GetHostName()[0])&&((owner->GetPort() > 0)||(owner->GetFirewalled())))
         {
            ShareFileTransfer * xfer;
            if (newTransferSessions.Get(owner, xfer) == B_ERROR)
            {
               ServerConnection * ownerConn = owner->GetConn() ? owner->GetConn() : PrimaryConnection();
               xfer = new ShareFileTransfer(downloadDir, (ownerConn ? ownerConn->Client() : NetClient())->GetLocalSessionID(), owner->GetInstallID(), owner->GetSupportsPartialHash() ? NUM_PARTIAL_HASH_BYTES : 0, _maxDownloadRate);
               xfer->SetConn(ownerConn);
               AddHandler(xfer);
               newTransferSessions.Put(owner, xfer);
            }
            xfer->AddRequestedFileName(item->GetFileName(), 0LL, _retainFilePaths->IsMarked() ? item->GetPath() : "", droppoint);
            FindHelpers(xfer, item, filelistMsg);
            if (droppoint) droppoint->y += 50;
         }
         else 
         {
            String errStr(str(STR_CANT_DOWNLOAD_FROM_USER));
            errStr += owner->GetDisplayHandle();
            errStr += str(STR_COMMA_NO_CONNECTION_INFORMATION_AVAILABLE);
            LogMessage(LOG_ERROR_MESSAGE, errStr());
         }
      }
   }

   // Set up the ShareFileTransfers to await their incoming connections from the remote owners...
   HashtableIterator<RemoteUserItem *, ShareFileTransfer *> iter = newTransferSessions.GetIterator();
   ShareFileTransfer * nextXfer;
   while(iter.GetNextValue(nextXfer) == B_NO_ERROR)
   {
      if (SetupNewDownload(*(iter.GetNextKey()), nextXfer, false) == B_NO_ERROR)
      {
         _transferList->AddItem(nextXfer);
         _transferList->ScrollTo(0, 999999.0f);  // scroll to the bottom
      }
      else
      {
         RemoveHandler(nextXfer);
         delete nextXfer;  // he's toast
      }
   }
   DequeueTransferSessions();
}

bool
ShareWindow ::
CanDownloadFrom(const RemoteUserItem * user) const
{
   ServerConnection * conn = user->GetConn() ? user->GetConn() : PrimaryConnection();
   const ShareNetClient * nc = conn ? conn->Client() : NetClient();
   if ((user->GetHostName()[0] == '\0')||((_requireTLS->IsMarked())&&(user->GetKeyFingerprint().IsEmpty()))) return false;
   return user->GetFirewalled() ? (nc->GetFirewalled() == false) : (user->GetPort() > 0);
}


// Tells (xfer) who else seems to have the file (item).  Only those are of use who can tell the MD5 of
// their file, as the name and size alone don't mean much.
void
ShareWindow ::
FindHelpers(ShareFileTransfer * xfer, const RemoteFileItem * item, const BMessage & filelistMsg)
{
   const RemoteUserItem * owner = item->GetOwner();
   int64 size;
   if ((_severalSenders->IsMarked() == false)||(owner->GetSupportsFileMD5() == false)||(item->GetAttributes().FindInt64("beshare:File Size", size) != B_NO_ERROR)) return;

   Queue<String> found;
   Hashtable<uint64, bool> installIDs;   // somebody may be there twice, on different servers
   (void) installIDs.Put(owner->GetInstallID(), true);

   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * user;
   while(iter.GetNextValue(user) == B_NO_ERROR)
   {
      const RemoteFileItem * file = user->GetFile(item->GetFileName());
      int64 hisSize;
      if ((file == NULL)||(user->GetSupportsFileMD5() == false)||(installIDs.ContainsKey(user->GetInstallID()))||
          (file->GetAttributes().FindInt64("beshare:File Size", hisSize) != B_NO_ERROR)||(hisSize != size)||(CanDownloadFrom(user) == false)) continue;

      // If his file was selected too, then it gets a download of its own
      bool selected = false;
      const RemoteFileItem * next;
      for (int32 i=0; filelistMsg.FindPointer("item", i, (void **)&next) == B_NO_ERROR; i++) if (next == file) selected = true;
      if (selected) continue;

      (void) installIDs.Put(user->GetInstallID(), true);
      (void) found.AddTail(user->GetUserKey());
   }
   if (found.HasItems()) xfer->SetHelperCandidates(item->GetFileName(), found);
}


ShareFileTransfer *
ShareWindow ::
StartHelper(ShareFileTransfer * forWhom, const String & userKey, const BDirectory & dir, const char * fileName, const char * path, off_t start, off_t length)
{
   RemoteUserItem * user;
   if ((_severalSenders->IsMarked() == false)||(_users.Get(userKey(), user) != B_NO_ERROR)||(CanDownloadFrom(user) == false)||
       (CountActiveSessions(false, NULL) >= _maxSimultaneousDownloadSessions)||
       (CountActiveSessions(false, user->GetSessionID()) >= _maxSimultaneousDownloadSessionsPerUser)) return NULL;

   ServerConnection * conn = user->GetConn() ? user->GetConn() : PrimaryConnection();
   ShareFileTransfer * xfer = new ShareFileTransfer(dir, (conn ? conn->Client() : NetClient())->GetLocalSessionID(), user->GetInstallID(), 0, forWhom->GetBandwidthLimit());
   xfer->SetHelperOf(forWhom, fileName, path, start, length);
   AddHandler(xfer);
   if (SetupNewDownload(user, xfer, false) != B_NO_ERROR)
   {
      RemoveHandler(xfer);
      delete xfer;
      return NULL;
   }
   _transferList->AddItem(xfer, _transferList->IndexOf(forWhom)+1);
   xfer->BeginTransfer();
   return xfer;
}


status_t ShareWindow :: SetupNewDownload(const RemoteUserItem * user, ShareFileTransfer * xfer, bool forceRemoteIsFirewalled)
{
   ServerConnection * userConn = user->GetConn() ? user->GetConn() : PrimaryConnection();
   ShareNetClient * nc = userConn ? userConn->Client() : NetClient();
   xfer->SetConn(userConn);
   if ((_requireTLS->IsMarked())&&(user->GetKeyFingerprint().IsEmpty()))
   {
      String errStr(str(STR_CANT_DOWNLOAD_FILES_FROM));
      errStr += user->GetUserString();
      errStr += str(STR_BECAUSE_NO_ENCRYPTION);
      LogMessage(LOG_ERROR_MESSAGE, errStr());
      return B_ERROR;
   }
   xfer->SetPeerKeyFingerprint(user->GetKeyFingerprint());
   if ((user->GetFirewalled())||(forceRemoteIsFirewalled))
   {
      if (nc->GetFirewalled())
      {
         String errStr(str(STR_CANT_DOWNLOAD_FILES_FROM));
         errStr += user->GetUserString();
         errStr += str(STR_BECAUSE_BOTH_OF_US_ARE_BEHIND_FIREWALLS);
         LogMessage(LOG_ERROR_MESSAGE, errStr());
      }
      else
      {
         if (xfer->InitAcceptSession(user->GetSessionID()) == B_NO_ERROR) return B_NO_ERROR;
         else
         {
            String errStr(str(STR_FILE_DOWNLOAD_ACCEPT_SESSION_FOR));
            errStr += user->GetUserString();
            errStr += str(STR_FAILED_TO_INITIALIZE);
            LogMessage(LOG_ERROR_MESSAGE, errStr());
         }
      }
   }
   else
   {
      // He's not firewalled so we can connect to him directly.
      if (xfer->InitConnectSession(user->GetHostName(), user->GetPort(), 0, user->GetSessionID()) == B_NO_ERROR) return B_NO_ERROR;
      else
      {
         String errStr(str(STR_FILE_DOWNLOAD_SESSION_TO));
         errStr += user->GetUserString();
         errStr += str(STR_FAILED_TO_INITIALIZE);
         LogMessage(LOG_ERROR_MESSAGE, errStr());
      }
   }

   return B_ERROR;
}

void
ShareWindow ::
SendConnectBackRequestMessage(ServerConnection * conn, const char * sessionID, uint16 port)
{
   ShareNetClient * nc = conn ? conn->Client() : NetClient();
   if (nc) nc->SendConnectBackRequestMessage(sessionID, port);
}

static int SortShareFileTransfersBySize(ShareFileTransfer * const & s1, ShareFileTransfer * const & s2, void * cookie)
{
   const ShareNetClient * nc = (const ShareNetClient *) cookie;
   uint64 nb1 = s1->GetNumBytesLeftToUpload(nc);
   uint64 nb2 = s2->GetNumBytesLeftToUpload(nc);
   return muscleCompare((nb1>0)?nb1:((uint64)-1), (nb2>0)?nb2:((uint64)-1));  // empty gets prioritized last!
}

// MUSCLE 6.11's SortByKey() takes a comparison functor object (with a Compare()
// method) rather than a raw function pointer, so wrap the function above.
class SortShareFileTransfersBySizeFunctor
{
public:
   int Compare(ShareFileTransfer * const & s1, ShareFileTransfer * const & s2, void * cookie) const
   {
      return SortShareFileTransfersBySize(s1, s2, cookie);
   }
};

void
ShareWindow ::
DequeueTransferSessions()
{
   if ((_dequeueCount == 0)&&(_shortestUploadsFirst->IsMarked()))
   {
      // First, make up a list of all current non-aborted uploads
      Hashtable<ShareFileTransfer *, bool> origList;
      uint32 numXfers = _transferList->CountItems();
      for (uint32 i=0; i<numXfers; i++)
      {
         ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
         if ((next->IsUploadSession())&&(next->IsFinished() == false)&&(next->ErrorOccurred() == false)) (void) origList.Put(next, true);
      }
      if (origList.GetNumItems() > 0)
      {
         // Then sort the list so that smallest transfers are first
         Hashtable<ShareFileTransfer *, bool> sortList = origList;
         sortList.SortByKey(SortShareFileTransfersBySizeFunctor(), NetClient());

         bool sortOrderChanged = false;
         if (sortList.GetNumItems() == origList.GetNumItems()) // paranoia
         {
            HashtableIterator<ShareFileTransfer *, bool> origIter = origList.GetIterator();
            HashtableIterator<ShareFileTransfer *, bool> sortIter = sortList.GetIterator();
            ShareFileTransfer * orig, * sort;
            while((origIter.GetNextKey(orig) == B_NO_ERROR)&&(sortIter.GetNextKey(sort) == B_NO_ERROR))
            {
               if (orig != sort)
               {
                  sortOrderChanged = true; 
                  break;
               }
            }
         }

         // Only bother the ListView if something is actually going to change
         if (sortOrderChanged)
         {
            _dequeueCount++;  // avoid infinite recursion from PauseAllUploads() and ResumeAllUploads()
            PauseAllUploads();
            {
               // Then update our xfer list so its upload-boxes are in the same order...
               HashtableIterator<ShareFileTransfer *, bool> sortListIter = sortList.GetIterator();
               for (uint32 j=0; j<numXfers; j++)
               {
                  ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(j);
                  if (sortList.ContainsKey(next))
                  {
                     ShareFileTransfer * replaceWith;
                     if (sortListIter.GetNextKey(replaceWith) == B_NO_ERROR) _transferList->ReplaceItem(j, replaceWith);
                                                                        else break;  // nothing left to replace!
                  }
               }
            }
            ResumeAllUploads();
            _dequeueCount--;
         }
      }
   }

   DequeueTransferSessions(true);
   DequeueTransferSessions(false);
   NetClient()->SetUploadStats(CountUploadSessions(), _maxSimultaneousUploadSessions, false);
}

uint32
ShareWindow ::
CountActiveSessions(bool upload, const char * optForSessionID) const
{
   uint32 numActive = 0;
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      if ((next->IsUploadSession() == upload)&&(next->IsActive())&&((optForSessionID == NULL)||(strcmp(optForSessionID, next->GetRemoteSessionID()) == 0))) numActive++;
   }
   return numActive;
}

// Returns the total number of upload sessions 
uint32
ShareWindow ::
CountUploadSessions() const
{
   uint32 numActive = 0;
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      if (next->IsUploadSession()) numActive++;
   }
   return numActive;
}

void
ShareWindow ::
SharesScanComplete()
{
   uint32 numItems = _transferList->CountItems();
   for (uint32 j=0; j<numItems; j++) ((ShareFileTransfer *) _transferList->ItemAt(j))->SharesScanComplete();
}

void
ShareWindow ::
DequeueTransferSessions(bool upload)
{
   int numToStart = (upload ? _maxSimultaneousUploadSessions : _maxSimultaneousDownloadSessions) - CountActiveSessions(upload, NULL);
   if (numToStart > 0)
   {
      uint32 numItems = _transferList->CountItems();
      for (uint32 j=0; j<numItems; j++)
      {
         ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(j);
         const char * nextSession = next->GetRemoteSessionID();
         if ((next->IsUploadSession() == upload)&&(next->IsWaitingOnLocal())&&
             (CountActiveSessions(upload, nextSession[0] ? nextSession : NULL) < (upload ? _maxSimultaneousUploadSessionsPerUser : _maxSimultaneousDownloadSessionsPerUser)))
         {
            next->BeginTransfer();
            if (--numToStart == 0) break;
         }
      }
   }
   UpdateDownloadButtonStatus();
}


void ShareWindow :: OpenTrackerFolder(const BDirectory & dir)
{
   BEntry entry(&dir, ".", true);
   entry_ref ref;
   if (entry.GetRef(&ref) == B_NO_ERROR)
   {
      BMessage msg(B_REFS_RECEIVED);
      msg.AddRef("refs", &ref);
      BMessenger("application/x-vnd.Be-TRAK").SendMessage(&msg);
   }
}


void ShareWindow :: SaveAttributesPreset(BMessage & saveMsg)
{
   saveMsg.MakeEmpty();

   saveMsg.what = 1;  // signal that we have a valid config

   int numColumns = _resultsView->CountColumns();
   if (numColumns > 0)
   {
      {
         int32 * displayOrder = new int32[numColumns];
         _resultsView->GetDisplayOrder(displayOrder);
         for (int di=1; di<numColumns; di++)
         {
            ShareColumn * col = (ShareColumn *) _resultsView->ColumnAt(displayOrder[di]);
            saveMsg.AddString("attrib", col->GetAttributeName());
            saveMsg.AddFloat("width", col->Width());
         }
         delete [] displayOrder;
      }
      {
         int32 * sortKeys = new int32[numColumns];
         CLVSortMode * sortModes = new CLVSortMode[numColumns];
         int32 numSortKeys = _resultsView->GetSorting(sortKeys, sortModes);
         for (int ds=0; ds<numSortKeys; ds++)
         {
            saveMsg.AddInt32("sortkey", sortKeys[ds]);
            saveMsg.AddInt32("sortmode", (int32)sortModes[ds]);
         }
         delete [] sortKeys;
         delete [] sortModes;
      }
   }
}

void ShareWindow :: RestoreAttributesPreset(const BMessage & restoreMsg)
{
   // Clear all existing columns....
   for (int32 i=_resultsView->CountColumns()-1; i>=1; i--)
   {
      BMessage remMsg(SHAREWINDOW_COMMAND_TOGGLE_COLUMN);
      remMsg.AddString("attrib", ((ShareColumn*)_resultsView->ColumnAt(i))->GetAttributeName());
      PostMessage(&remMsg);
   }

   // And then add the saved ones
   const char * addColName;
   for (int32 j=0; restoreMsg.FindString("attrib", j, &addColName) == B_NO_ERROR; j++)
   {
      float width;
      if (restoreMsg.FindFloat("width", j, &width) != B_NO_ERROR) width = 70.0f;
      
      BMessage addMsg(SHAREWINDOW_COMMAND_TOGGLE_COLUMN);
      addMsg.AddString("attrib", addColName);
      addMsg.AddFloat("width", width);
      PostMessage(&addMsg);
   }

   // After all new columns are added, then restore the saved sorting prefs
   BMessage sortMsg(restoreMsg);
   sortMsg.what = SHAREWINDOW_COMMAND_RESTORE_SORTING;
   PostMessage(&sortMsg);
}

MessageRef ShareWindow :: MakeBannedMessage(uint64 time, const MessageRef & optBase) const
{
   MessageRef ret = optBase;
   if (ret()) ret()->what = ShareFileTransfer::TRANSFER_COMMAND_REJECTED;
         else ret = GetMessageFromPool(ShareFileTransfer::TRANSFER_COMMAND_REJECTED);

   if (ret()) ret()->AddInt64("timeleft", time);
   return ret;
}

void ShareWindow :: RemoveLRUItem(BMenu * menu, const BMessage & msg)
{
   int32 idx;
   if ((msg.FindInt32("index", &idx) == B_NO_ERROR)&&(idx >= 0)&&(idx < menu->CountItems())) 
      delete menu->RemoveItem(idx);
}

void ShareWindow :: MessageReceived(BMessage * msg)
{
   switch(msg->what)
   {
      case B_MOVE_TARGET:
      {
         entry_ref dirref;
         if (msg->FindRef("directory", &dirref) == B_NO_ERROR)
         {
            BDirectory directory(&dirref);
            BEntry entry;
            directory.GetEntry(&entry);
            BPath path;
            entry.GetPath(&path);

            const char *filename;
            if (msg->FindString("name", &filename) == B_NO_ERROR)
            {
               BEntry fileentry(&directory, filename);
               if (fileentry.Exists())
               {
                  // Determine where the file was dropped, by reading the attribute
                  // that indicates its position. NOTE: this code does not support
                  // big-endian bfs mounted on x86, or little-endian bfs mounted on PPC
                  struct {
                     char uninteresting_data[12];
                     BPoint point;
                  } pinfo;

                  if (BNode(&fileentry).ReadAttr(B_HOST_IS_LENDIAN?"_trk/pinfo_le":"_trk/pinfo", B_RAW_TYPE, 0, &pinfo, sizeof(pinfo)) != sizeof(pinfo)) pinfo.point.Set(-1,-1);
                  
                  // remove the entry, which was created for us by the receiver
                  fileentry.Remove();
                  BMessage downloads;
                  if (msg->FindMessage("be:originator-data", &downloads) == B_NO_ERROR) RequestDownloads(downloads, directory, (pinfo.point.x >= 0.0)?&pinfo.point:NULL);
               }
            }
         }
      }
      break;       

      case SHAREWINDOW_COMMAND_BAN_USER:
      {
         uint64 now = real_time_clock_usecs();
         uint64 dur;
         if (msg->FindInt64("duration", (int64*) &dur) != B_NO_ERROR) dur = 0;
         const char * durstr;
         if (msg->FindString("durstr", &durstr) == B_NO_ERROR)
         {
            uint32 ip;
            for (int i=0; (msg->FindInt32("ip", i, (int32*) &ip) == B_NO_ERROR); i++)
            {
               char buf[256];
               char ipbuf[16]; Inet_NtoA(ip, ipbuf);
               sprintf(buf, str(STR_USER_AT_IP_PS_BANNED_FOR), ipbuf); 
               String temp(buf);
               temp += ' ';
               temp += durstr;
               LogMessage(LOG_INFORMATION_MESSAGE, temp());
               _bans.Put(ip, (dur > 0) ? (now + dur) : ((uint64)-1));
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_FILE_SHARING_ENABLED:
         _sharingEnabled->SetMarked(!_sharingEnabled->IsMarked());
         NetClient()->SetFileSharingEnabled(_sharingEnabled->IsMarked());
         UpdateTitleBar();  // refresh the shared-file count in the header banner
      break;

      case SHAREWINDOW_COMMAND_SET_AUTO_AWAY:
      {
         int32 aa;
         if (msg->FindInt32("autoaway", &aa) == B_NO_ERROR) _idleTimeoutMinutes = aa;
      }
      break;

      case SHAREWINDOW_COMMAND_SET_COMPRESSION_LEVEL:
      {
         int32 compLevel;
         if (msg->FindInt32("complevel", &compLevel) == B_NO_ERROR) 
         {
            _compressionLevel = compLevel;
            NetClient()->UpdateEncoding();
         }
      }
      break;

      case SHAREWINDOW_COMMAND_UNIDLE:
      {
         if (strcmp(_userStatusEntry->Text(), (_oneTimeAwayStatus.Length() > 0) ? _oneTimeAwayStatus() : _awayStatus()) == 0)
         {
            _oneTimeAwayStatus = "";
            String revertTo((_revertToStatus.Length() > 0) ? _revertToStatus() : FACTORY_DEFAULT_USER_STATUS);
            _revertToStatus = "";
            _userStatusEntry->SetText(revertTo());
            BMessage csMsg(SHAREWINDOW_COMMAND_USER_CHANGED_STATUS);
            MessageReceived(&csMsg);  // do this synchronously!
         }
      }
      break;

      case SHAREWINDOW_COMMAND_USER_SELECTED_USER_NAME:
      {
         if (modifiers() & B_CONTROL_KEY) RemoveLRUItem(_userNameMenu, *msg);
         else
         {
            const char * username;
            if (msg->FindString("username", &username) == B_NO_ERROR) 
            {
               if (strcmp(username, _userNameEntry->Text()))
               {
                  _userNameEntry->SetText(username);
                  PostMessage(SHAREWINDOW_COMMAND_USER_CHANGED_NAME);
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS:
      {
         if (modifiers() & B_CONTROL_KEY) RemoveLRUItem(_userStatusMenu, *msg);
         else
         {
            const char * userstatus;
            if (msg->FindString("userstatus", &userstatus) == B_NO_ERROR) 
            {
               if (strcmp(userstatus, _userStatusEntry->Text()))
               {
                  _userStatusEntry->SetText(userstatus);
                  PostMessage(SHAREWINDOW_COMMAND_USER_CHANGED_STATUS);
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_SWITCH_TO_PAGE:
      {
         int32 page;
         if (msg->FindInt32("page", &page) == B_NO_ERROR) 
         {
            SwitchToPage(page);
            UpdateTitleBar();  
         }
      }
      break;

      case SHAREWINDOW_COMMAND_SET_PAGE_SIZE:
      {
         int32 l;
         if (msg->FindInt32("pagesize", &l) == B_NO_ERROR) _pageSize = l;
      }
      break;
 
      case SHAREWINDOW_COMMAND_TOGGLE_FILE_LOGGING:
      {
         bool newState = !_toggleFileLogging->IsMarked();
         if (newState == false) 
         {
            LogMessage(LOG_INFORMATION_MESSAGE, str(STR_LOGGING_DISABLED));
            CloseLogFile();
         }
         _toggleFileLogging->SetMarked(newState);
         if (newState) LogMessage(LOG_INFORMATION_MESSAGE, str(STR_LOGGING_ENABLED));
      }
      break;

      case SHAREWINDOW_COMMAND_PRINT_STARTUP_MESSAGES:
         if (_acceptThread.GetPort() > 0)
         {
            char temp[150];
            sprintf(temp, str(STR_BESHARE_IS_LISTENING_ON_PORT_PERCENTU), _acceptThread.GetPort());
            LogMessage(LOG_INFORMATION_MESSAGE, temp);
         }
         else LogMessage(LOG_ERROR_MESSAGE, str(STR_COULDNT_START_FILE_SHARING_THREAD));

         GenerateSettingsMessage(_stateMessage);  // also save our starting config for later comparisons
      break;

      case SHAREWINDOW_COMMAND_PREVIOUS_PAGE:
         SwitchToPage(((int)_currentPage)-1);
         UpdateTitleBar();
      break;

      case SHAREWINDOW_COMMAND_NEXT_PAGE:
         SwitchToPage(_currentPage+1);
         UpdateTitleBar();
      break;

      case SHAREWINDOW_COMMAND_QUERY_IN_PROGRESS_ANIM:
         DrawQueryInProgress(_queryInProgressRunner != NULL);
      break;

      case SHAREWINDOW_COMMAND_SAVE_ATTRIBUTE_PRESET:
      {
         uint32 which;
         if ((msg->FindInt32("which", (int32*)&which) == B_NO_ERROR)&&(which < ARRAYITEMS(_attribPresets)))
         {
            BMessage & saveMsg = _attribPresets[which];
            SaveAttributesPreset(saveMsg);
            _restorePresets[which]->SetEnabled(true);   // since there is now something to restore in this slot...
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RESTORE_ATTRIBUTE_PRESET:
      {
         uint32 which;
         if ((msg->FindInt32("which", (int32*) &which) == B_NO_ERROR)&&(which < ARRAYITEMS(_attribPresets))) RestoreAttributesPreset(_attribPresets[which]);
         else 
         {
            BMessage settingsMsg;
            if (msg->FindMessage("settings", &settingsMsg) == B_NO_ERROR) RestoreAttributesPreset(settingsMsg);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RESTORE_SORTING:
      {
         int32 numColumns = _resultsView->CountColumns();
         int32 * sortKeys = new int32[numColumns];
         CLVSortMode * sortModes = new CLVSortMode[numColumns];
         int32 numSortKeys = 0;
         for (int i=0; ((i<numColumns)&&(msg->FindInt32("sortkey", i, &sortKeys[i]) == B_NO_ERROR)); i++)
         {
            int32 temp;
            sortModes[i] = (msg->FindInt32("sortmode", i, &temp) == B_NO_ERROR) ? (CLVSortMode)temp : NoSort;
            numSortKeys++;
         }
         if (numSortKeys > 0) _resultsView->SetSorting(numSortKeys, sortKeys, sortModes);
         delete [] sortKeys;
         delete [] sortModes;
      }
      break;

      case PrivateChatWindow::PRIVATE_WINDOW_CLOSED:
      {
         PrivateChatWindow * w;
         if ((msg->FindPointer("which", (void **) &w) == B_NO_ERROR)&&(_privateChatWindows.Remove(w) == B_NO_ERROR))
         {
            BMessage stateMsg;
            if (msg->FindMessage("state", &stateMsg) == B_NO_ERROR) SavePrivateWindowInfo(stateMsg);
         }
      }
      break;

      case PrivateChatWindow::PRIVATE_WINDOW_USER_TEXT_CHANGED:
      {
         PrivateChatWindow * w;
         const char * target;
         if ((msg->FindPointer("which", (void **) &w) == B_NO_ERROR)&&
             (msg->FindString("users", &target) == B_NO_ERROR)&&
             (_privateChatWindows.ContainsKey(w))) 
         {
            _privateChatWindows.Put(w, target);
            UpdatePrivateWindowUserList(w, target);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW:
      {
         const char * target;
         if (msg->FindString("users", &target) != B_NO_ERROR) target = _lastPrivateMessageTarget();

         uint32 idx = _privateChatWindows.GetNumItems();
         const BMessage * archive = (idx < _privateChatInfos.GetNumItems()) ? _privateChatInfos.GetItemAt(idx) : NULL;
         const BMessage blank;
         PrivateChatWindow * pcw = new PrivateChatWindow(_toggleFileLogging->IsMarked(), archive?*archive:blank, idx, this, (strlen(target) > 0) ? target : NULL);
         pcw->ReadyToRun();
         _privateChatWindows.Put(pcw, target);
         UpdatePrivateWindowUserList(pcw, target);

         // tell the ReflowingTextView how to send us querychange messages when "beshare://" is clicked
         BMessage qMsg(SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY);
         qMsg.AddBool("activate", true);
         pcw->SetCommandURLTarget(BMessenger(this), qMsg, BMessage(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW));
         UpdatePrivateChatWindowsColors();
         pcw->Show();
      }
      break;       

      case SHAREWINDOW_COMMAND_CHECK_FOR_MORIBUND_CONNECTIONS:
      {
         if (_idleSendPending)
         {         
            SendChatText(_onIdleString, NULL);
            _idleSendPending = false;
         }

         bigtime_t now = system_time();
         for (int i=_transferList->CountItems()-1; i>=0; i--)
         {
            ShareFileTransfer * next = (ShareFileTransfer *)_transferList->ItemAt(i);
            bigtime_t nextT = next->LastTransferTime();
            if ((next->IsUploadSession())&&(nextT > 0LL))
            {
               bigtime_t diff = now - nextT;
               if (diff > MORIBUND_TIMEOUT_SECONDS*1000000LL)
               {
                  printf("Connection %i is moribund, aborting!\n", i);
                  next->AbortSession(true);
               }
            } 
         }

         // Check for auto-away every minute, too
         if ((_idleTimeoutMinutes > 0)&&(now > _lastInteractionAt + (_idleTimeoutMinutes * 60 * 1000000))) MakeAway();

         // If we haven't any server activity recent
         NetClient()->CheckServer();

         // Let's also see if our settings have changed.  If they have, we'll save to disk now (in case we crash before we quit)
         BMessage temp;
         GenerateSettingsMessage(temp);  // _settingMsg is saved to disk by the application object later (we are only holding a reference to it)
         if (AreMessagesEqual(temp, _stateMessage) == false)
         {
            ((ShareApplication*)be_app)->SaveSettings(temp);
            _stateMessage = temp;
         }
      }
      break;

      case SHAREWINDOW_COMMAND_LAUNCH_TRANSFER_ITEM:
      {
         int32 nextIndex;
         for (int i=0; ((nextIndex = _transferList->CurrentSelection(i)) >= 0); i++) ((ShareFileTransfer *)_transferList->ItemAt(nextIndex))->LaunchCurrentItem();
      }
      break;

      case SHAREWINDOW_COMMAND_SELECT_LANGUAGE:
      {
         int32 l;
         if (msg->FindInt32("language", &l) == B_NO_ERROR)
         {
            _language = l;
            _languageSet = true;
            char temp[200];
            sprintf(temp, str(STR_LANGUAGE_SELECTED), GetLanguageName(_language, false));
            LogMessage(LOG_INFORMATION_MESSAGE, temp);
         }
      }
      break;
 
      case SHAREWINDOW_COMMAND_OPEN_SHARED_FOLDER:
         OpenTrackerFolder(_shareDir);
      break;

      case SHAREWINDOW_COMMAND_OPEN_LOGS_FOLDER:
         OpenTrackerFolder(GetLogsDir());
      break;

      case SHAREWINDOW_COMMAND_OPEN_DOWNLOADS_FOLDER:
         OpenTrackerFolder(_downloadsDir);
      break;

      case SHAREWINDOW_COMMAND_SELECT_USER:
      {
         String strng = _fileNameQueryEntry->Text();
         int atIndex = strng.IndexOf('@');
         if (_fullUserQueries->IsMarked()) strng = "*";
                                      else if (atIndex >= 0) strng = strng.Substring(0, atIndex)();  // only the file part, pleez
         strng += '@';

         bool filesThere = false;
         int32 nextIndex;
         for (int i=0; ((nextIndex = _usersView->CurrentSelection(i)) >= 0); i++) 
         {
            RemoteUserItem * next = (RemoteUserItem *)_usersView->ItemAt(nextIndex);
            if (i > 0) strng += ',';
            strng += next->GetSessionID(); 
            if ((GetFirewalled() == false)||(next->GetFirewalled() == false)) filesThere = true;
         }
         if (filesThere)
         {
            _fileNameQueryEntry->SetText(strng());
            SetQueryEnabled(false);
            SetQueryEnabled(true, false);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RESET_LAYOUT: 
         ResetLayout();
      break;

      case SHAREWINDOW_COMMAND_SET_ADVERTISED_BANDWIDTH:
      {
         const char * label;
         if ((msg->FindString("label", &label) == B_NO_ERROR)&&(msg->FindInt32("bps", (int32 *) &_uploadBandwidth) == B_NO_ERROR)) NetClient()->SetUploadBandwidth(label, _uploadBandwidth);
      }
      break;

      case SHAREWINDOW_COMMAND_SET_UPLOAD_LIMIT:
         (void) msg->FindInt32("num", (int32 *) &_maxSimultaneousUploadSessions);
         DequeueTransferSessions();
      break;

      case SHAREWINDOW_COMMAND_SET_DOWNLOAD_LIMIT:
         (void) msg->FindInt32("num", (int32 *) &_maxSimultaneousDownloadSessions);
         DequeueTransferSessions();
      break;

      case SHAREWINDOW_COMMAND_SET_UPLOAD_PER_USER_LIMIT:
         (void) msg->FindInt32("num", (int32 *) &_maxSimultaneousUploadSessionsPerUser);
         DequeueTransferSessions();
      break;

      case SHAREWINDOW_COMMAND_SET_DOWNLOAD_PER_USER_LIMIT:
         (void) msg->FindInt32("num", (int32 *) &_maxSimultaneousDownloadSessionsPerUser);
         DequeueTransferSessions();
      break;

      case SHAREWINDOW_COMMAND_CLEAR_CHAT_LOG:
         ClearChatLog();
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_FIREWALLED:
         // The user is taking manual control: stop auto-managing firewalled and
         // record their new preference (this is what gets persisted).
         _mapperManagesFirewalled = false;
         _mapperClearedFirewalled = false;
         _userIntendedFirewalled = !NetClient()->GetFirewalled();
         SetFirewalledMode(_userIntendedFirewalled);
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_AUTO_PORT_FORWARD:
         _autoPortForwardEnabled = !_autoPortForwardEnabled;
         _autoPortForward->SetMarked(_autoPortForwardEnabled);
         if (_autoPortForwardEnabled) StartPortMapper();
                                 else StopPortMapper();
      break;

      case SHAREWINDOW_COMMAND_TEST_REACHABILITY:
         LogMessage(LOG_INFORMATION_MESSAGE, str(STR_TESTING_REACHABILITY));
         if (_portMapper == NULL) StartPortMapper();  // spin up the worker (it also attempts a mapping)
         if (_portMapper) _portMapper->ProbeReachability();
         else LogMessage(LOG_WARNING_MESSAGE, str(STR_CANT_TEST_REACHABILITY));
      break;

      case SHAREWINDOW_COMMAND_PROMPT_USER_STATUS:
         // Header status menu "Custom…": ask for an arbitrary presence string.
         (new StatusPromptWindow(BMessenger(this), NetClient()->GetLocalUserStatus()))->Show();
      break;

      case SHAREWINDOW_COMMAND_OPEN_SETTINGS:
      {
         // Snapshot the current settings for the window's controls; every control targets us
         // and sends the same SHAREWINDOW_COMMAND_* messages the old menu did, so the existing
         // handlers/state apply the changes.
         BMessage st;
         st.AddBool("autoportforward",   _autoPortForwardEnabled);
         st.AddBool("firewalled",        _firewalled->IsMarked());
         st.AddBool("requiretls",        _requireTLS->IsMarked());
         st.AddBool("loginonstartup",    _loginOnStartup->IsMarked());
         st.AddBool("autoupdateservers", _autoUpdateServers->IsMarked());
         st.AddBool("sharingenabled",    _sharingEnabled->IsMarked());
         st.AddBool("shortestfirst",     _shortestUploadsFirst->IsMarked());
         st.AddBool("autoclear",         _autoClearCompletedDownloads->IsMarked());
         st.AddBool("retainpaths",       _retainFilePaths->IsMarked());
         st.AddBool("severalsenders",    _severalSenders->IsMarked());
         st.AddBool("notifications",     _showNotifications->IsMarked());
         st.AddBool("customcolors",      GetCustomColorsEnabled());
         st.AddBool("fulluserqueries",   _fullUserQueries->IsMarked());
         st.AddBool("hideownecho",       _hideOwnEcho);
         st.AddBool("askaboutservers",   _askAboutServers);
         st.AddBool("autodetectspeed",   _autoDetectSpeed);
         st.AddBool("logging",           _toggleFileLogging->IsMarked());
         st.AddInt32("uploads",          (int32)_maxSimultaneousUploadSessions);
         st.AddInt32("uploadsperuser",   (int32)_maxSimultaneousUploadSessionsPerUser);
         st.AddInt32("downloads",        (int32)_maxSimultaneousDownloadSessions);
         st.AddInt32("downloadsperuser", (int32)_maxSimultaneousDownloadSessionsPerUser);
         st.AddInt32("bandwidth",        (int32)_uploadBandwidth);
         st.AddInt32("pagesize",         (int32)_pageSize);
         st.AddInt32("autoaway",         (int32)_idleTimeoutMinutes);
         st.AddInt32("complevel",        (int32)_compressionLevel);
         st.AddString("username",        NetClient()->GetLocalUserName());
         st.AddString("userstatus",      NetClient()->GetLocalUserStatus());
         if (_portMapper)
         {
            st.AddInt32("reachable",    _portMapper->GetReachability());
            st.AddString("internetip",  _portMapper->GetInternetIP()());
            st.AddInt32("extport",      _portMapper->GetExternalPort());
         }
         ShareSettingsWindow * sw = new ShareSettingsWindow(BMessenger(this), st);
         _settingsMessenger = BMessenger(sw);   // so reachability verdicts can refresh its status line live
         sw->Show();
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_NOTIFICATIONS:
         _showNotifications->SetMarked(!_showNotifications->IsMarked());
         SetNotificationsEnabled(_showNotifications->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_CUSTOM_COLORS:
         SetCustomColorsEnabled(!GetCustomColorsEnabled());
         UpdateColors();
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_REQUIRE_TLS:
         _requireTLS->SetMarked(!_requireTLS->IsMarked());
      break;

      case BESHARE_PORT_MAP_REPORT:
      {
         // Status update from the PortMapper worker thread.
         int32 state = PORT_MAP_STATE_IDLE;
         (void) msg->FindInt32("state", &state);

         int32 reachable = -1;
         const bool isReachReport = (msg->FindInt32("reachable", &reachable) == B_NO_ERROR);

         const char * text = NULL;
         if (msg->FindString("message", &text) == B_NO_ERROR)
         {
            // The mapper retries every RETRY_SECONDS and reports the same failure
            // each time; don't spam the chat log with identical consecutive lines
            // (reachability verdicts still always show, as they are user-driven).
            if ((isReachReport)||(_lastPortMapLogMsg != text))
            {
               LogMessageType lt = ((state == PORT_MAP_STATE_FAILED)||(isReachReport && reachable == 0)) ? LOG_WARNING_MESSAGE : LOG_INFORMATION_MESSAGE;
               LogMessage(lt, text);
               if (!isReachReport) _lastPortMapLogMsg = text;
            }
         }

         if (isReachReport)
         {
            // External-reachability verdict from the probe: mark the title with ✓ (reachable)
            // or ✗ (behind NAT / unreachable), show the real public IP, and notify.
            const char * netIP = NULL;
            int32 rport = 0;
            (void) msg->FindString("internet_ip", &netIP);
            (void) msg->FindInt32("external_port", &rport);
            if ((rport == 0)&&(_acceptThread.GetPort() > 0)) rport = _acceptThread.GetPort();
            if (reachable != -1)
            {
               char rbuf[112];
               const char * rmark = (reachable == 1) ? " \xE2\x9C\x93" : " \xE2\x9C\x97";  // U+2713 ✓ / U+2717 ✗
               if ((netIP)&&(netIP[0])&&(rport > 0)) snprintf(rbuf, sizeof(rbuf), "%s:%ld%s", netIP, (long)rport, rmark);
               else if ((netIP)&&(netIP[0]))         snprintf(rbuf, sizeof(rbuf), "%s%s", netIP, rmark);
               else                                   snprintf(rbuf, sizeof(rbuf), "port %ld%s", (long)rport, rmark);
               _publicMappingStr = rbuf;
               UpdateTitleBar();
            }
            ShowNotification("HiShare",
                             (reachable == 1) ? str(STR_NOTIFY_REACHABLE)
                           : (reachable == 0) ? str(STR_NOTIFY_NOT_REACHABLE)
                                              : str(STR_NOTIFY_REACHABILITY_UNKNOWN),
                             text ? text : "");

            // Refresh the Settings window's status line, if one is open (a dead
            // messenger just drops the message).
            {
               BMessage up(ShareSettingsWindow::MSG_REACH_UPDATE);
               up.AddInt32("reachable", reachable);
               up.AddString("internetip", netIP ? netIP : "");
               up.AddInt32("extport", rport);
               (void) _settingsMessenger.SendMessage(&up);
            }

            // The reachability probe — NOT the mere presence of a router mapping — is
            // the real test of whether peers can connect to us directly.  A mapping
            // can "succeed" on the router yet leave us unreachable behind CGNAT, so
            // let the verdict drive the auto-managed "I'm Firewalled" flag: reachable
            // => off (direct downloads); not reachable => ON, so downloads fall back
            // to firewalled/connect-back mode and non-firewalled peers can still get
            // files from us.  Only while the mapper is managing it (user hasn't taken
            // manual control via the "I'm behind a firewall" toggle).
            if ((_mapperManagesFirewalled)&&(reachable != -1))
            {
               bool wantFirewalled = (reachable == 0);
               if (NetClient()->GetFirewalled() != wantFirewalled)
               {
                  SetFirewalledMode(wantFirewalled);
                  _mapperClearedFirewalled = (wantFirewalled == false);
                  LogMessage(wantFirewalled ? LOG_WARNING_MESSAGE : LOG_INFORMATION_MESSAGE,
                     wantFirewalled
                       ? str(STR_FIREWALLED_ENABLED)
                       : str(STR_FIREWALLED_DISABLED));
               }
            }
            break;
         }

         if (state == PORT_MAP_STATE_MAPPED)
         {
            // Publish "ip:port" (or just the port if the WAN IP is unknown) in
            // the title bar so the user can see they are reachable from outside.
            const char * extIP = NULL;
            int32 extPort = 0;
            bool verified = true;
            (void) msg->FindString("external_ip", &extIP);
            (void) msg->FindInt32("external_port", &extPort);
            (void) msg->FindBool("verified", &verified);
            char buf[96];
            const char * mark = verified ? " \xE2\x9C\x93" : " (?)";  // U+2713 CHECK MARK when confirmed
            if ((extIP)&&(extIP[0])) snprintf(buf, sizeof(buf), "%s:%ld%s", extIP, (long)extPort, mark);
                                else snprintf(buf, sizeof(buf), "port %ld%s", (long)extPort, mark);
            _publicMappingStr = buf;
            UpdateTitleBar();

            // Advertise the port peers can actually reach: normally our accept
            // port, but the router may have granted a different external one
            // (e.g. after a conflict with an existing mapping on our port).
            if (extPort > 0)
               for (uint32 ci=0; ci<_connections.GetNumItems(); ci++) _connections[ci]->Client()->SetAdvertisedPort(extPort);

            // NOTE: a router mapping does NOT by itself mean we are reachable (CGNAT
            // can still block us), so we do NOT clear "I'm Firewalled" here.  The
            // external-reachability probe that runs right after mapping is the real
            // test and drives the flag in the isReachReport branch above.
         }
         else if ((state == PORT_MAP_STATE_LOST)||(state == PORT_MAP_STATE_FAILED)||(state == PORT_MAP_STATE_REMOVED))
         {
            _publicMappingStr = "";
            UpdateTitleBar();

            // The mapping (and with it any router-granted external port) is gone:
            // go back to advertising our local accept port.
            if (_acceptThread.GetPort() > 0)
               for (uint32 ci=0; ci<_connections.GetNumItems(); ci++) _connections[ci]->Client()->SetAdvertisedPort((int32)_acceptThread.GetPort());

            // If we had automatically turned "I'm Firewalled" off, put it back to
            // the user's own preference now that the mapping is gone, so they are
            // not left advertising a port the router no longer forwards.
            if ((_mapperManagesFirewalled)&&(_mapperClearedFirewalled))
            {
               _mapperClearedFirewalled = false;
               if (_userIntendedFirewalled != NetClient()->GetFirewalled())
               {
                  SetFirewalledMode(_userIntendedFirewalled);
                  if (_userIntendedFirewalled)
                     LogMessage(LOG_WARNING_MESSAGE, str(STR_FIREWALLED_ENABLED_AGAIN));
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_CHAT_FILTER:
      {
         BMenuItem * mi;
         if (msg->FindPointer("source", (void **) &mi) == B_NO_ERROR) mi->SetMarked(!mi->IsMarked());
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_FULL_USER_QUERIES:
         _fullUserQueries->SetMarked(!_fullUserQueries->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_HIDE_OWN_ECHO:
         _hideOwnEcho = !_hideOwnEcho;
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_AUTO_DETECT_SPEED:
         _autoDetectSpeed = !_autoDetectSpeed;
         if (_autoDetectSpeed)
         {
            // Publish whatever we've measured so far (if anything); otherwise the next
            // sample with upload activity will advertise it.
            if (_measuredUploadBps > 0) _ApplyMeasuredUploadSpeed();
         }
         else
         {
            // Back to the manual preset: re-publish the user's chosen bandwidth (or the
            // "unknown" default of 0 -> "?") on every connection.
            const char * label = (_uploadBandwidth > 0) ? "manual" : "?";
            char rbuf[32];
            if (_uploadBandwidth > 0) { char b[24]; GetByteSizeString(_uploadBandwidth/8, b); snprintf(rbuf, sizeof(rbuf), "%s/s", b); label = rbuf; }
            for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetUploadBandwidth(label, _uploadBandwidth);
         }
      break;

      case SHAREWINDOW_COMMAND_SAMPLE_UPLOAD_SPEED:
      {
         // Periodic (2s) sample of our upload AND download throughput.  Track the best
         // sustained rate seen this session in each direction; when auto-detect is on and
         // a rate improves, advertise the upload rate as our bandwidth and refresh the
         // header so the user sees the measured speeds.
         const bigtime_t now = system_time();
         if (_lastUlSampleTime > 0)
         {
            const bigtime_t dt = now - _lastUlSampleTime;
            if (dt > 0)
            {
               bool improved = false;
               const uint64 dUp = (_totalBytesUploaded   >= _lastUlSampleBytes) ? (_totalBytesUploaded   - _lastUlSampleBytes) : 0;
               const uint64 dDn = (_totalBytesDownloaded >= _lastDlSampleBytes) ? (_totalBytesDownloaded - _lastDlSampleBytes) : 0;
               if (dUp > 0)
               {
                  const uint64 bps = (dUp * 8ULL * 1000000ULL) / (uint64)dt;   // bits/sec (presets are in bits/sec)
                  if (bps > (uint64)_measuredUploadBps) { _measuredUploadBps = (uint32)((bps > 0xFFFFFFFFULL) ? 0xFFFFFFFFULL : bps); improved = true; if (_autoDetectSpeed) _ApplyMeasuredUploadSpeed(); }
               }
               if (dDn > 0)
               {
                  const uint64 bps = (dDn * 8ULL * 1000000ULL) / (uint64)dt;
                  if (bps > (uint64)_measuredDownloadBps) { _measuredDownloadBps = (uint32)((bps > 0xFFFFFFFFULL) ? 0xFFFFFFFFULL : bps); improved = true; }
               }
               if ((improved)&&(_autoDetectSpeed)) UpdateConnectStatus(false);  // show the new peak in the header
            }
         }
         _lastUlSampleBytes = _totalBytesUploaded;
         _lastDlSampleBytes = _totalBytesDownloaded;
         _lastUlSampleTime  = now;
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_SHORTEST_UPLOADS_FIRST:
         _shortestUploadsFirst->SetMarked(!_shortestUploadsFirst->IsMarked());
         DequeueTransferSessions();
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_AUTOCLEAR_COMPLETED_DOWNLOADS:
         _autoClearCompletedDownloads->SetMarked(!_autoClearCompletedDownloads->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_SEVERAL_SENDERS:
         _severalSenders->SetMarked(!_severalSenders->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_RETAIN_FILE_PATHS:
         _retainFilePaths->SetMarked(!_retainFilePaths->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_LOGIN_ON_STARTUP:
         _loginOnStartup->SetMarked(!_loginOnStartup->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_AUTOUPDATE_SERVER_LIST:
         _autoUpdateServers->SetMarked(!_autoUpdateServers->IsMarked());
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_ASK_ABOUT_SERVERS:
      {
         int32 value;
         _askAboutServers = (msg->FindInt32("be:value", &value) == B_NO_ERROR) ? (value == B_CONTROL_ON) : (_askAboutServers == false);
      }
      break;

      case SHAREWINDOW_COMMAND_SERVER_LIST_DOWNLOADED:
      {
         const char * server;
         for (int32 i=0; msg->FindString("remove", i, &server) == B_NO_ERROR; i++)
         {
            (void) _delistedServers.AddTail(server);
            RemoveServerItem(server, false);
         }
         for (int32 i=0; msg->FindString("add", i, &server) == B_NO_ERROR; i++) UpdaterCommandReceived("addserver", server);

         StartBeShareServerListDownload();
      }
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_RECOMMEND_SERVER:
      {
         int32 connID;
         ServerConnection * conn;
         if ((msg->FindInt32("connid", &connID) == B_NO_ERROR)&&((conn = FindConnectionByID(connID)) != NULL))
         {
            const String server = conn->GetServerName();
            const int32 index = FindServer(_recommendedServers, server);
            if (index >= 0)
            {
               (void) _recommendedServers.RemoveItemAt(index);
               PublishRecommendedServers();
               LogMessage(LOG_INFORMATION_MESSAGE, (String(str(STR_SERVER_NOT_RECOMMENDED_ANYMORE))+server)());
            }
            else
            {
               // Make sure that it is of any use to others
               BMessage reply(SHAREWINDOW_COMMAND_RECOMMENDED_SERVER_CHECKED);
               reply.AddString("server", server());
               (void) StartServerCheck(server, BMessenger(this), reply);
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RECOMMENDED_SERVER_CHECKED:
      {
         const char * server;
         int32 result;
         if ((msg->FindString("server", &server) == B_NO_ERROR)&&(msg->FindInt32("result", &result) == B_NO_ERROR))
         {
            if (result == SERVER_CHECK_OK)
            {
               if (FindServer(_recommendedServers, server) < 0) (void) _recommendedServers.AddTail(server);
               PublishRecommendedServers();
               LogMessage(LOG_INFORMATION_MESSAGE, (String(str(STR_SERVER_RECOMMENDED))+server)());

               // Its own users know it already
               uint32 numOthers = 0;
               for (uint32 i=0; i<_connections.GetNumItems(); i++) if ((_connections[i]->IsConnected())&&(_connections[i]->GetServerName().EqualsIgnoreCase(server) == false)) numOthers++;
               if (numOthers == 0) LogMessage(LOG_WARNING_MESSAGE, str(STR_SERVER_RECOMMENDED_TO_NOBODY));
            }
            else LogMessage(LOG_ERROR_MESSAGE, (String(str((result == SERVER_CHECK_NOT_PUBLIC) ? STR_SERVER_NOT_PUBLIC : STR_SERVER_NO_ANSWER))+server)());
         }
      }
      break;

      case SHAREWINDOW_COMMAND_ASK_ABOUT_SERVER:
         AskAboutNextServer();
      break;

      case SHAREWINDOW_COMMAND_SERVER_QUESTION_ANSWERED:
      {
         const String server = _serverInQuestion;
         _serverInQuestion.Clear();

         int32 which;
         if ((server.Length() > 0)&&(msg->FindInt32("which", &which) == B_NO_ERROR))
         {
            if (which == 2)
            {
               // Only now, so that nobody can make us connect to anything without our user's consent
               BMessage reply(SHAREWINDOW_COMMAND_PROPOSED_SERVER_CHECKED);
               reply.AddString("server", server());
               (void) StartServerCheck(server, BMessenger(this), reply);
            }
            else
            {
               if (which == 0) _askAboutServers = false;
               if (_declinedServers.GetNumItems() >= MAX_DECLINED_SERVERS) (void) _declinedServers.RemoveHead();
               (void) _declinedServers.AddTail(server);
            }
         }
         AskAboutNextServer();
      }
      break;

      case SHAREWINDOW_COMMAND_PROPOSED_SERVER_CHECKED:
      {
         const char * server;
         int32 result;
         if ((msg->FindString("server", &server) == B_NO_ERROR)&&(msg->FindInt32("result", &result) == B_NO_ERROR))
         {
            if (result == SERVER_CHECK_OK) AddServerItem(server, false, -1);
            else LogMessage(LOG_ERROR_MESSAGE, (String(str((result == SERVER_CHECK_NOT_PUBLIC) ? STR_SERVER_NOT_PUBLIC : STR_SERVER_NO_ANSWER))+server)());
         }
      }
      break;

      // Called by our BMessageTransceiverThreads when they have generated new events for us to handle.
      case MUSCLE_THREAD_SIGNAL:
      {
         // Check for any new messages from our HTTP thread
         uint32 code;
         MessageRef next;
         while(_checkServerListThread.GetNextEventFromInternalThread(code, &next) >= 0)
         {
            switch(code)
            {
               case MTT_EVENT_INCOMING_MESSAGE:
                  if (next())
                  {
                     String nextString;
                     for (int i=0; next()->FindString(PR_NAME_TEXT_LINE, i, nextString) == B_NO_ERROR; i++)
                     {
                        int hashIndex = nextString.IndexOf('#');
                        if (hashIndex >= 0) nextString = nextString.Substring(0, hashIndex);

                        if (nextString.StartsWith("beshare_"))
                        {
                           StringTokenizer tok(nextString()+8, "="); // GCC7 stupid warning here.
                           const char * param = tok.GetNextToken();
                           if (param)
                           { 
                              const char * val = tok.GetRemainderOfString();
                              String valStr(val?val:"");
                              UpdaterCommandReceived(String(param).Trim()(), valStr.Trim()());
                           }
                        }
                     }
                  }
               break;

               // We get this when we successfully connect to the updater server HTTP server
               case MTT_EVENT_SESSION_CONNECTED:
               {
                  MessageRef pmsg = GetMessageFromPool();
                  if (pmsg())
                  { 
                    if (g_servertest == 0)
                    {
                      pmsg()->AddString(PR_NAME_TEXT_LINE,
                        "GET /servers.txt HTTP/1.1\nUser-Agent: BeShare/" VERSION_STRING
                        "\nHost: " AUTO_UPDATER_SERVER "\n\n");
                      _checkServerListThread.SendMessageToSessions(pmsg);
                    }
                    if (g_servertest == 1)
                    {
                      pmsg()->AddString(PR_NAME_TEXT_LINE,
                        "GET /servers.txt HTTP/1.1\nUser-Agent: BeShare/" VERSION_STRING
                        "\nHost: " SECOND_AUTO_UPDATER_SERVER "\n\n");
                      _checkServerListThread.SendMessageToSessions(pmsg);
                    }
                  }
               }
               break;

               // We get this when the HTTP server closes the session... here we can clean up
               case MTT_EVENT_SESSION_DETACHED:
               if (g_servertest == 1)
               {  
                  _checkServerListThread.ShutdownInternalThread();
               }
                
               if (g_servertest == 0)
               {
                  g_servertest = 1;

                  ThreadWorkerSessionRef plainSessionRef(new ThreadWorkerSession());
                  plainSessionRef()->SetGateway(AbstractMessageIOGatewayRef(new PlainTextMessageIOGateway));

                  if(_checkServerListThread.AddNewConnectSession(SECOND_AUTO_UPDATER_SERVER, 80, plainSessionRef) != B_NO_ERROR)
                  {
                     _checkServerListThread.ShutdownInternalThread();        
                  }
               }
               break;
            }
         }

         // Check for any new incoming TCP connections from our accept thread
         while(_acceptThread.GetNextReplyFromInternalThread(next) >= 0)
         {
            if (next())
            {
               switch(next()->what)
               {
                  case AST_EVENT_NEW_SOCKET_ACCEPTED:
                  {
                     RefCountableRef tag;
                     if (next()->FindTag(AST_NAME_SOCKET, tag) == B_NO_ERROR)
                     {
                        // MUSCLE 6.11 hands us the accepted connection as a
                        // ConstSocketRef stored in the message tag (it closes
                        // itself when the last reference goes away).
                        ConstSocketRef socket(tag, true);
                        uint32 remoteIP;
                        if ((socket())&&(_sharingEnabled->IsMarked())&&((remoteIP = GetPeerIPAddress(socket, false)) > 0))
                        {
                           uint64 banTime = IPBanTimeLeft(remoteIP);
                           if (banTime > 0)
                           {
                              // Tell the poor bastard he's banned, before we hang up on him
                              MessageRef banRef = MakeBannedMessage(banTime, MessageRef());
                              if (banRef()) SendAndHangUp(socket, *banRef());
                           }
                           else
                           {
                              ShareFileTransfer * newSession = new ShareFileTransfer(_shareDir, NetClient()->GetLocalSessionID(), 0, 0, _maxUploadRate);
                              newSession->SetConn(PrimaryConnection());  // provisional; re-bound to the peer's own connection once it identifies itself (BindConnToRemoteSession)
                              AddHandler(newSession);
                              newSession->SetRequireEncryption(_requireTLS->IsMarked());
                              if (newSession->InitSocketUploadSession(socket, remoteIP, CountActiveSessions(true, NULL) >= _maxSimultaneousUploadSessions) == B_NO_ERROR) _transferList->AddItem(newSession);
                              else
                              {
                                 LogMessage(LOG_ERROR_MESSAGE, str(STR_COULDNT_START_SHAREFILETRANSFER_SESSION));
                                 RemoveHandler(newSession);
                                 delete newSession;
                              }
                              UpdateDownloadButtonStatus();
                              DequeueTransferSessions();
                           }
                        }
                        // (no explicit CloseSocket needed: the ConstSocketRef
                        //  closes the connection when it goes out of scope here.)
                     }
                  }
                  break;
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_REMOVE_SESSION:
      {
         ShareFileTransfer * who;
         if ((msg->FindPointer("who", (void **) &who) == B_NO_ERROR)&&(_transferList->HasItem(who)))
         {
            RemoveHandler(who);
            _transferList->RemoveItem(who);
            delete who;
            DequeueTransferSessions();
         }
      }
      break;

      case SHAREWINDOW_COMMAND_CONNECT_ADDITIONAL_SERVER:
      {
         const char * server;
         if (msg->FindString("server", &server) != B_NO_ERROR)
         {
            // No server given: this is the menu click.  Ask which server to add
            // (prefilled with the main entry field's text as a starting point).
            (new AddServerWindow(BMessenger(this), _serverEntry->Text()))->Show();
            break;
         }
         if (server[0])
         {
            ServerConnection * existing = FindConnectionByServerName(server);
            if (existing)
            {
               // An offline connection to that server (e.g. restored from the
               // last session) just gets brought back online; only complain if
               // it's already up.
               if ((existing->IsConnected())||(existing->IsConnecting())) LogMessage(LOG_WARNING_MESSAGE, str(STR_ALREADY_CONNECTED_TO_SERVER));
               else
               {
                  ResetAutoReconnectState(existing, true);
                  ReconnectToServer(existing);
               }
            }
            else
            {
               ServerConnection * conn = AddConnection(server);
               if (conn)
               {
                  ReconnectToServer(conn);
                  UpdateServerColumnVisibility();
               }
               else
               {
                  char buf[80];
                  snprintf(buf, sizeof(buf), str(STR_CONNECTION_LIMIT_REACHED), (int) MAX_SERVER_CONNECTIONS);
                  LogMessage(LOG_ERROR_MESSAGE, buf);
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_CONNECT_ALL_SERVERS:
      {
         // Connect to every server in the known-server menu in one shot: existing
         // connections are brought online, missing ones get a fresh connection, up
         // to the MAX_SERVER_CONNECTIONS cap.  Servers past the cap are reported.
         //
         // The known-server menu is a grab-bag (it can contain "localhost", our own
         // public IP, and different names for the same box), so we filter as we go:
         // skip loopback/localhost, skip our own public IP (self-connect), and skip any
         // server that resolves to a box we're already on — a second session to the same
         // muscled just makes the server drop us.
         int skipped = 0;

         Queue<uint32> takenIPs;  // IPs we must not open a (second) session to
         {
            const uint32 own = ResolveServerIPv4(_portMapper ? _portMapper->GetInternetIP()() : "");
            if ((own != 0)&&(takenIPs.IndexOf(own) < 0)) (void) takenIPs.AddTail(own);
            for (uint32 i=0; i<_connections.GetNumItems(); i++)
            {
               ServerConnection * c = _connections[i];
               if (((c->IsConnected())||(c->IsConnecting()))&&(c->GetServerName().Length() > 0))
               {
                  const uint32 ip = ResolveServerIPv4(c->GetServerName()());
                  if ((ip != 0)&&(takenIPs.IndexOf(ip) < 0)) (void) takenIPs.AddTail(ip);
               }
            }
         }

         // The idle/unnamed primary connection is reused for the first server we
         // actually connect, instead of being left empty beside a new connection.
         ServerConnection * primary = PrimaryConnection();
         bool primaryFree = (primary)&&(primary->GetServerName().Length() == 0)&&
                            (primary->IsConnected() == false)&&(primary->IsConnecting() == false);

         for (int i=0; i<_serverMenu->CountItems(); i++)
         {
            const char * server = _serverMenu->ItemAt(i)->Label();
            if ((server == NULL)||(server[0] == '\0')) continue;
            if (strncasecmp(server, "localhost", 9) == 0) continue;   // never dial ourselves

            ServerConnection * existing = FindConnectionByServerName(server);
            if (existing)
            {
               if ((existing->IsConnected() == false)&&(existing->IsConnecting() == false))
               {
                  ResetAutoReconnectState(existing, true);
                  ReconnectToServer(existing);
               }
               continue;
            }

            const uint32 ip = ResolveServerIPv4(server);
            if (IsLoopbackIPv4(ip)) continue;                          // 127.0.0.0/8
            if ((ip != 0)&&(takenIPs.IndexOf(ip) >= 0)) continue;      // self / same box as an existing connection

            if (GetConnectionCount() >= MAX_SERVER_CONNECTIONS) { skipped++; continue; }

            ServerConnection * conn;
            if ((primaryFree)&&(primary->GetServerName().Length() == 0))
            {
               _serverEntry->SetText(server);
               ResetAutoReconnectState(primary, true);
               ReconnectToServer(primary);  // the primary follows the server field
               conn = primary;
            }
            else
            {
               conn = AddConnection(server);
               if (conn) ReconnectToServer(conn);
            }
            if ((conn)&&(ip != 0)&&(takenIPs.IndexOf(ip) < 0)) (void) takenIPs.AddTail(ip);
         }

         UpdateServerColumnVisibility();
         UpdateConnectStatus(true);

         if (skipped > 0)
         {
            char buf[160];
            snprintf(buf, sizeof(buf), str(STR_CONNECT_ALL_LIMIT_REACHED), (int)MAX_SERVER_CONNECTIONS, skipped);
            LogMessage(LOG_WARNING_MESSAGE, buf);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_CONNECT_CONNECTION:
      {
         int32 connID;
         ServerConnection * conn;
         if ((msg->FindInt32("connid", &connID) == B_NO_ERROR)&&((conn = FindConnectionByID(connID)) != NULL)&&
             (conn->IsConnected() == false)&&(conn->IsConnecting() == false))
         {
            ResetAutoReconnectState(conn, true);
            ReconnectToServer(conn);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_DISCONNECT_CONNECTION:
      {
         int32 connID;
         ServerConnection * conn;
         if ((msg->FindInt32("connid", &connID) == B_NO_ERROR)&&((conn = FindConnectionByID(connID)) != NULL))
         {
            if (conn == PrimaryConnection()) PostMessage(SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER);  // keeps the usual logging
            else
            {
               ResetAutoReconnectState(conn, true);
               conn->Client()->DisconnectFromServer();
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_REMOVE_CONNECTION:
      {
         int32 connID;
         ServerConnection * conn;
         if ((msg->FindInt32("connid", &connID) == B_NO_ERROR)&&((conn = FindConnectionByID(connID)) != NULL))
         {
            // The primary connection can't be removed; treat the click as a disconnect.
            if (conn == PrimaryConnection()) PostMessage(SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER);
            else
            {
               String s(str(STR_REMOVED_CONNECTION_TO));
               s += conn->GetServerName();
               RemoveConnection(conn);
               UpdateServerColumnVisibility();
               LogMessage(LOG_INFORMATION_MESSAGE, s());
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RETRY_IF_SENDER_IS_BACK:
      {
         // While a download from someone who had left was still trying, he may have come back.  That
         // was too early to restart it then, and too late to be noticed now, so we have to look.
         ShareFileTransfer * who;
         if ((msg->FindPointer("who", (void **) &who) == B_NO_ERROR)&&(_transferList->HasItem(who))&&(who->IsActive() == false)&&(who->GetRemoteInstallID() > 0))
         {
            HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
            RemoteUserItem * user;
            while(iter.GetNextValue(user) == B_NO_ERROR)
            {
               // Later sessions have higher IDs.  An older one may still be listed, but wouldn't help.
               if ((user->GetInstallID() == who->GetRemoteInstallID())&&
                   (user->GetConn() == who->GetConn())&&
                   (atoi(user->GetSessionID()) > atoi(who->GetRemoteSessionID())))
               {
                  RestartDownloadsFor(user, who);
                  break;
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_RETRY_VIA_CONNECT_BACK:
      {
         // A direct TCP connection to a supposedly non-firewalled peer never came
         // up.  If we're reachable ourselves, retry the download once in accept/
         // connect-back mode: his advertised address may be unusable (CGNAT, broken
         // port forwarding) while he can still connect out to us just fine.
         ShareFileTransfer * who;
         if ((msg->FindPointer("who", (void **) &who) == B_NO_ERROR)&&(_transferList->HasItem(who)))
         {
            bool restarted = false;
            RemoteUserItem * user;
            ServerConnection * conn = who->GetConn() ? who->GetConn() : PrimaryConnection();
            ShareNetClient * nc = conn ? conn->Client() : NetClient();
            if ((who->IsUploadSession() == false)&&(who->IsActive() == false)&&
                (nc->GetFirewalled() == false)&&
                (_users.Get(MakeUserKey(conn, who->GetRemoteSessionID())(), user) == B_NO_ERROR))  // is he still online?
            {
               who->ForgetRemoteAddress();  // so the restarted session runs in accept (connect-back) mode
               if ((who->SetLocalSessionID(nc->GetLocalSessionID()) == B_NO_ERROR)&&
                   (SetupNewDownload(user, who, true) == B_NO_ERROR))
               {
                  String s(str(STR_COULDNT_CONNECT_DIRECTLY_TO));
                  s += user->GetUserString();
                  s += str(STR_RETRYING_VIA_CONNECT_BACK);
                  LogMessage(LOG_INFORMATION_MESSAGE, s());
                  who->RestartSession();
                  RefreshTransferItem(who);
                  DequeueTransferSessions();
                  restarted = true;
               }
            }
            // Couldn't (or shouldn't) retry: deliver the disconnect notification
            // that the MTT handler suppressed in anticipation of this retry.
            if (restarted == false) FileTransferDisconnected(who);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_CLEAR_FINISHED_DOWNLOADS:
      {
         for (int i=_transferList->CountItems()-1; i>=0; i--)
         {
            ShareFileTransfer * next = (ShareFileTransfer *)_transferList->ItemAt(i);
            if (next->IsFinished())
            {
               RemoveHandler(next);
               _transferList->RemoveItem(i);
               delete next;  
            }
         }
         UpdateDownloadButtonStatus();
      }
      break;

      case SHAREWINDOW_COMMAND_RESULT_SELECTION_CHANGED:
         UpdateDownloadButtonStatus();
      break;

      case SHAREWINDOW_COMMAND_CANCEL_DOWNLOADS:
      {
         Queue<ShareFileTransfer *> killList;
         int32 nextIndex;
         for (int i=0; ((nextIndex = _transferList->CurrentSelection(i)) >= 0); i++) 
         {
            ShareFileTransfer * next = (ShareFileTransfer *)_transferList->ItemAt(nextIndex);
            killList.AddTail(next);
         }
         for (int j=killList.GetNumItems()-1; j>=0; j--)
         {
            RemoveHandler(killList[j]);
            _transferList->RemoveItem(killList[j]);
            delete killList[j];
         }
         DequeueTransferSessions();
         UpdateDownloadButtonStatus();
      }
      break;

      case SHAREWINDOW_COMMAND_BEGIN_DOWNLOADS:
      {
         BMessage filelistMsg;
         int32 nextIndex;
         for (int32 i=0; ((nextIndex =_resultsView->CurrentSelection(i)) >= 0); i++)
            filelistMsg.AddPointer("item", _resultsView->ItemAt(nextIndex));
         RequestDownloads(filelistMsg, _downloadsDir, NULL);
         _resultsView->DeselectAll();
         UpdateDownloadButtonStatus();
      }
      break;
 
      case SHAREWINDOW_COMMAND_USER_CHANGED_NAME:
         SetLocalUserName(String(_userNameEntry->Text()).Trim()());
      break;

      case SHAREWINDOW_COMMAND_USER_CHANGED_STATUS:
      {
         bool a;
         if ((msg->FindBool("auto", &a) != B_NO_ERROR)||(a == false)) 
         {
            _lastInteractionAt = system_time();
            _revertToStatus = _oneTimeAwayStatus = "";
         }
         SetLocalUserStatus(String(_userStatusEntry->Text()).Trim()());
      }
      break;

      case SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER:
         if (AnyAutoReconnectPending()) LogMessage(LOG_INFORMATION_MESSAGE, str(STR_AUTO_RECONNECT_SEQUENCE_TERMINATED));
         ResetAutoReconnectState(PrimaryConnection(), true);  // user intervened, so reset count
         UpdateConnectStatus(false);     // make sure disconnect button goes disabled
         NetClient()->DisconnectFromServer();
      break;

      case SHAREWINDOW_COMMAND_ABOUT:
      {
         char temp[512];
         snprintf(temp, sizeof(temp),
            "HiShare v%s\n\n"
            "It all started as an update to BeShare 3.04 — the classic\n"
            "MUSCLE file-sharing & chat client — modernized for Haiku.\n\n"
            "Original BeShare by Jeremy Friesner & Vitaliy Mikitchenko.\n"
            "Haiku modernization by atomozero.\n"
            "https://github.com/atomozero/HiShare\n\n"
            "This software may contain\n"
            "traces of peanuts and LLM.",
            VERSION_STRING);
         BAlert * alert = new BAlert(str(STR_ABOUT_BESHARE), temp,
                                     "OK", NULL, NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
         alert->Go();
      }
      break;

      case SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER:
         ResetAutoReconnectState(PrimaryConnection(), true);  // user intervened, so reset count
         ReconnectToServer(PrimaryConnection());

         // "Connect" means "go online": also bring up any extra connection
         // that has a server name but isn't online yet (e.g. at startup).
         for (uint32 xc=1; xc<_connections.GetNumItems(); xc++)
         {
            ServerConnection * extra = _connections[xc];
            if ((extra->IsConnected() == false)&&(extra->IsConnecting() == false)&&(extra->GetServerName().Length() > 0))
            {
               ResetAutoReconnectState(extra, true);
               ReconnectToServer(extra);
            }
         }
      break;

      case SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY:
      {
         if (modifiers() & B_CONTROL_KEY) RemoveLRUItem(_queryMenu, *msg);
         else
         {
            const char * s = _fileNameQueryEntry->Text();
            if (msg->FindString("query", &s) == B_NO_ERROR)
            {
               String q(s);
               q = q.Trim();
               _fileNameQueryEntry->SetText(q());
            }

            bool activate;
            if ((_queryEnabled)||((msg->FindBool("activate", &activate) == B_NO_ERROR)&&(activate)))
            {
               // force the query to be re-sent
               SetQueryEnabled(false);
               SetQueryEnabled(true);
            }
         }
      }
      break;
 
      case SHAREWINDOW_COMMAND_USER_CHANGED_SERVER:  // user committed new server text (Enter / focus-out)
      {
         // Committing a new address in the server field means "(re)connect to it".
         // Only tear down an existing connection when the typed address actually
         // differs from the server the primary connection is on, so clicking away
         // (focus-out) without a real change — or re-entering the same address —
         // doesn't needlessly drop the current connection.
         const char * typed = _serverEntry->Text();
         ServerConnection * pc = PrimaryConnection();
         const bool differs = ((pc == NULL)||(strcasecmp(typed, pc->GetServerName()()) != 0));
         if ((strlen(typed) > 0)&&((IsConnected() == false)||(differs)))
         {
            ResetAutoReconnectState(pc, true);  // user intervened, so reset count
            PostMessage(SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER);
         }
         else UpdateConnectStatus(false);
      }
      break;

      case SHAREWINDOW_COMMAND_USER_SELECTED_SERVER:  // user selected server from pop-up
      {
         if (modifiers() & B_CONTROL_KEY) RemoveLRUItem(_serverMenu, *msg);
         else
         {
            const char * server;
            if (msg->FindString("server", &server) == B_NO_ERROR) SetServer(server);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_ENABLE_QUERY:
         _fileNameQueryEntry->MakeFocus(false);
         SetQueryEnabled(true);
      break;

      case SHAREWINDOW_COMMAND_DISABLE_QUERY:
         SetQueryEnabled(false);
      break;

      case SHAREWINDOW_COMMAND_TOGGLE_COLUMN:
      {
         const char * attrName;
         if (msg->FindString("attrib", &attrName) == B_NO_ERROR)
         {
            BMenuItem * mi;
            if (_attribMenuItems.Get(attrName, mi) == B_NO_ERROR)
            {
               mi->SetMarked(!mi->IsMarked());
               ShareColumn * sc;
               if (_columns.Get(attrName, sc) == B_NO_ERROR)
               {
                  float newWidth;
                  if (msg->FindFloat("width", &newWidth) == B_NO_ERROR) sc->SetWidth(newWidth);

                  bool isVisible = (_resultsView->IndexOfColumn(sc) >= 0);
                  if ((isVisible)&&(mi->IsMarked() == false)) 
                  {
                     _activeAttribs.Remove(sc->GetAttributeName());
                     _resultsView->RemoveColumn(sc);
                  }
                  else if ((isVisible == false)&&(mi->IsMarked())) 
                  {
                     float w = DEFAULT_COLUMN_WIDTH;
                     if (_activeAttribs.Get(sc->GetAttributeName(), w) == B_NO_ERROR) sc->SetWidth(w);
                                                                                 else _activeAttribs.Put(sc->GetAttributeName(), sc->Width());
                     _resultsView->AddColumn(sc);
                  }
               }
            }
         }
      }
      break;

      case SHAREWINDOW_COMMAND_AUTO_RECONNECT:
      {
         // The runner message is tagged with the connID of the connection to retry.
         int32 connID;
         ServerConnection * conn = (msg->FindInt32("connid", &connID) == B_NO_ERROR) ? FindConnectionByID(connID) : PrimaryConnection();
         if (conn)
         {
            if ((conn->IsConnecting() == false)&&(conn->IsConnected() == false)) DoAutoReconnect(conn);
                                                                            else ResetAutoReconnectState(conn, false);
         }
      }
      break;

      case SHAREWINDOW_COMMAND_SHOW_COLOR_PICKER:
         if ((_colorPicker)&&(_colorPicker->Lock() == false)) _colorPicker = NULL;
         if (_colorPicker)
         {
            _colorPicker->Show();
            _colorPicker->Activate();
            _colorPicker->Unlock();
         }
         else
         {
            _colorPicker = new ColorPicker(this);
            _colorPicker->Show();
         }
      break;
      
       case SHAREWINDOW_COMMAND_REQUEST_INFO:
      {
        BMessage filelistMsg;
        int32 nextIndex;
        for (int32 i=0; ((nextIndex =_resultsView->CurrentSelection(i)) >= 0); i++)
            filelistMsg.AddPointer("item", _resultsView->ItemAt(nextIndex));
        RemoteInfo::ShowInfo(filelistMsg);
      }
      break;

      case B_SIMPLE_DATA:
         // Files/folders dropped onto the window from Tracker: add them to the
         // shared folder.  (Non-drop B_SIMPLE_DATA falls through to the base.)
         if ((msg->WasDropped())&&(msg->HasRef("refs"))) AddDroppedRefsToShared(msg);
                                                    else ChatWindow :: MessageReceived(msg);
      break;

     default:
         ChatWindow :: MessageReceived(msg);
      break;
   }
}

void ShareWindow :: UpdateColors()
{
   ChatWindow::UpdateColors();

   UpdateTextViewColors(_serverEntry->TextView());
   UpdateTextViewColors(_userNameEntry->TextView());
   UpdateTextViewColors(_userStatusEntry->TextView());
   UpdateTextViewColors(_fileNameQueryEntry->TextView());

   UpdateColumnListViewColors(_usersView);
   UpdateColumnListViewColors(_resultsView);

   UpdatePrivateChatWindowsColors();
   RefreshTransfersFor(NULL);
}

void ShareWindow :: UpdatePrivateChatWindowsColors()
{
   BMessage updateAllColors(CHATWINDOW_COMMAND_COLOR_CHANGED);
   for (int i=0; i<NUM_COLORS; i++)
   {
      const rgb_color & col = GetColor(i);
      updateAllColors.AddInt32("color", i);
      SaveColorToMessage("rgb", col, updateAllColors);
   }
      
   HashtableIterator<PrivateChatWindow *, String> iter = _privateChatWindows.GetIterator();
   PrivateChatWindow * priv = NULL;
   while (iter.HasMoreKeys())
   {
      iter.GetNextKey(priv);
      priv->PostMessage(&updateAllColors);
   }
}

// Returns true iff dotted-decimal version (candidate) is newer than (current),
// comparing component by component (so "3.10" > "3.9", which atof() got wrong).
static bool IsVersionNewer(const char * candidate, const char * current)
{
   const char * a = candidate;
   const char * b = current;
   while ((*a)||(*b))
   {
      int na = atoi(a);
      int nb = atoi(b);
      if (na != nb) return (na > nb);
      const char * da = strchr(a, '.');
      const char * db = strchr(b, '.');
      a = da ? da+1 : "";
      b = db ? db+1 : "";
      if ((!*a)&&(!*b)) break;
   }
   return false;
}

void ShareWindow :: UpdaterCommandReceived(const char * key, const char * value)
{
   if (value[0])
   {
      if (strcmp(key, "version") == 0)
      {
         // The server's "version" broadcast announces the latest *BeShare* release,
         // which is unrelated to HiShare's own version line — comparing them would
         // nag HiShare users to "upgrade" to a BeShare build.  HiShare 1.0 has no
         // update channel yet, so ignore this key.  (void)IsVersionNewer keeps the
         // helper referenced for when HiShare gets its own update feed.
         (void)&IsVersionNewer;
      }
      else if (strcmp(key, "addserver")    == 0)
      {
         // Our own list knows better which servers are gone
         if ((IsServerNameValid(value))&&(FindServer(_delistedServers, value) < 0))
         {
            if (FindServer(_listedServers, value) < 0) (void) _listedServers.AddTail(value);
            AddServerItem(value, false, -1);
         }
      }
      else if (strcmp(key, "removeserver") == 0) RemoveServerItem(value, false);
   }
}


void
ShareWindow :: MenusBeginning()
{
   ChatWindow::MenusBeginning();

   // Rebuild the Connections submenu to reflect the current connection set:
   // each connection gets its own submenu with Connect/Disconnect (and Remove
   // for non-primary connections).
   if (_connectionsMenu)
   {
      BMenuItem * old;
      while((old = _connectionsMenu->RemoveItem((int32)0)) != NULL) delete old;

      for (uint32 i=0; i<_connections.GetNumItems(); i++)
      {
         ServerConnection * conn = _connections[i];
         String label = (conn->GetServerName().Length() > 0) ? conn->GetServerName() : String(str(STR_NO_SERVER));
         if (i == 0) label += str(STR_PRIMARY_CONNECTION);
              if (conn->IsConnecting())         label += str(STR_CONNECTION_IS_CONNECTING);
         else if (conn->IsConnected() == false) label += str(STR_CONNECTION_IS_OFFLINE);

         BMenu * sub = new BMenu(label());

         const bool online = ((conn->IsConnected())||(conn->IsConnecting()));
         BMessage * m = new BMessage(online ? SHAREWINDOW_COMMAND_DISCONNECT_CONNECTION : SHAREWINDOW_COMMAND_CONNECT_CONNECTION);
         m->AddInt32("connid", conn->GetConnID());
         sub->AddItem(new BMenuItem(online ? str(STR_DISCONNECT) : str(STR_ST_CONNECT_BTN), m));

         if ((conn->IsConnected())&&(IsServerWellKnown(conn->GetServerName()) == false))
         {
            BMessage * rec = new BMessage(SHAREWINDOW_COMMAND_TOGGLE_RECOMMEND_SERVER);
            rec->AddInt32("connid", conn->GetConnID());
            BMenuItem * recItem = new BMenuItem(str(STR_RECOMMEND_SERVER), rec);
            recItem->SetMarked(FindServer(_recommendedServers, conn->GetServerName()) >= 0);
            sub->AddItem(recItem);
         }

         if (i > 0)
         {
            BMessage * rm = new BMessage(SHAREWINDOW_COMMAND_REMOVE_CONNECTION);
            rm->AddInt32("connid", conn->GetConnID());
            sub->AddItem(new BMenuItem(str(STR_REMOVE_CONNECTION), rm));
         }

         BMenuItem * subItem = new BMenuItem(sub);   // the submenu supplies the label
         subItem->SetMarked(conn->IsConnected());
         sub->SetTargetForItems(this);
         _connectionsMenu->AddItem(subItem);
      }
   }
}

void ShareWindow :: MakeAway()
{
   _idle = true;
   String away = (_oneTimeAwayStatus.Length() > 0) ? _oneTimeAwayStatus : _awayStatus;
   if (strcmp(_userStatusEntry->Text(), away()) != 0)
   {
      _revertToStatus = _userStatusEntry->Text();
      _userStatusEntry->SetText(away());
      BMessage sMsg(SHAREWINDOW_COMMAND_USER_CHANGED_STATUS);
      sMsg.AddBool("auto", true);  // so as not reset the _lastInteractionTime
      PostMessage(&sMsg);
   }
}

void
ShareWindow ::
LogMessage(LogMessageType type, const char * text, const char * optSessionID, const rgb_color * optTextColor, bool isPersonal, ChatWindow * optEchoTo)
{
   // Ignore messages that match our ignore pattern.
   if ((_ignorePattern.Length() > 0)&&(optSessionID))
   {
      RemoteUserItem * user = FindUserBySessionID(optSessionID);
      if ((user)&&(MatchesUserFilter(user, _ignorePattern()))) return;
   }

   const rgb_color watchColor = GetColor(COLOR_WATCH);
   if ((optSessionID)&&((optEchoTo == NULL)||(optEchoTo == this))&&(type == LOG_REMOTE_USER_CHAT_MESSAGE))
   {
      RemoteUserItem * user = FindUserBySessionID(optSessionID);
      if (user)
      {
         if (isPersonal)
         {
            BMessage toPriv(LOG_REMOTE_USER_CHAT_MESSAGE);
            toPriv.AddString("text", text);
            toPriv.AddString("sid", optSessionID);

            PrivateChatWindow * nextWin;
            HashtableIterator<PrivateChatWindow*, String> iter = _privateChatWindows.GetIterator();
            while(iter.GetNextKey(nextWin) == B_NO_ERROR) if ((MatchesUserFilter(user, iter.GetNextValue()->Cstr()))&&(nextWin->PostMessage(&toPriv) == B_NO_ERROR)) _messageWasSentToPrivateChatWindow = true;

            if ((_messageWasSentToPrivateChatWindow == false)&&(_autoPrivPattern.Length() > 0))
            {
               // check to see if this message should trigger the automatic creation
               // of a private chat window.
               if (MatchesUserFilter(user, _autoPrivPattern()))
               {
                  DoBeep(SYSTEM_SOUND_PRIVATE_MESSAGE_RECEIVED);
                  BMessage pcmsg(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW);
                  pcmsg.AddString("users", optSessionID);
                  MessageReceived(&pcmsg);
                  LogMessage(type, text, optSessionID, optTextColor, isPersonal, optEchoTo);
                  return;
               }
            }
         }
         else if (MatchesUserFilter(user, _watchPattern())) 
         {
            optTextColor = &watchColor;
            DoBeep(SYSTEM_SOUND_WATCHED_USER_SPEAKS);
         }
      }
   }

   ChatWindow::LogMessage(type, text, optSessionID, optTextColor, isPersonal, optEchoTo);
   _messageWasSentToPrivateChatWindow = false;
}

bool
ShareWindow :: OkayToLog(LogMessageType type, LogDestinationType dest, bool isPrivate) const
{
   if (((dest == DESTINATION_LOG_FILE)&&(_toggleFileLogging->IsMarked() == false)) ||
       ((dest == DESTINATION_DISPLAY)&&(_messageWasSentToPrivateChatWindow))) return false;

   int whichFilter = -1;
   switch(type)
   {
      case LOG_INFORMATION_MESSAGE:      whichFilter = FILTER_INFO_MESSAGES;    break;
      case LOG_WARNING_MESSAGE:          whichFilter = FILTER_WARNING_MESSAGES; break; 
      case LOG_ERROR_MESSAGE:            whichFilter = FILTER_ERROR_MESSAGES;   break;
      case LOG_LOCAL_USER_CHAT_MESSAGE:
      case LOG_REMOTE_USER_CHAT_MESSAGE: whichFilter = isPrivate ? FILTER_PRIVATE_MESSAGES : FILTER_CHAT; break;
      case LOG_USER_EVENT_MESSAGE:       whichFilter = FILTER_USER_EVENTS;      break;
      case LOG_UPLOAD_EVENT_MESSAGE:     whichFilter = FILTER_UPLOADS;          break;
      default:                           /* avoid compiler warning */           break;
   }

   return (whichFilter == -1) ? true : _filterItems[dest][whichFilter]->IsMarked();
}

 
void
ShareWindow ::
UpdateLRUMenu(BMenu * menu, const char * lookfor, uint32 what, const char * fieldName, int maxSize, bool caseSensitive, uint32 maxLabelLen)
{
   // Put the query into the query list, or move it to the top
   for (int i=menu->CountItems()-1; i>=0; i--)
   {
      const char * label;
      const BMessage * msg = menu->ItemAt(i)->Message();
      if ((msg)&&(msg->FindString(fieldName, &label) == B_NO_ERROR)&&((caseSensitive ? strcmp(label, lookfor) : strcasecmp(label, lookfor)) == 0))
      {
         // move this item to the top of the menu
         // switch this item with the first item in the menu
         if (i > 0) menu->AddItem(menu->RemoveItem(i), 0);
         return;
      }
   }

   // add item to end of menu
   BMessage * msg = new BMessage(what);
   msg->AddString(fieldName, lookfor);
   String lookForStr(lookfor);
   if (lookForStr.Length() > maxLabelLen) lookForStr = lookForStr.Substring(0, maxLabelLen) + B_UTF8_ELLIPSIS;
   menu->AddItem(new BMenuItem(lookForStr(), msg), 0);

   // Don't let the menu get too long though
   while(menu->CountItems() > maxSize) delete menu->RemoveItem(maxSize);
}

void
ShareWindow ::
SetQueryEnabled(bool e, bool putInQueryMenu)
{
   if (e != _queryEnabled)
   {
      _queryEnabled = e;
      if (_queryEnabled) 
      {
         // If there is an '@' sign, split the string into separate filename and username queries
         String fileExp(_fileNameQueryEntry->Text());
         String userExp;   // default == empty == "*"

         fileExp = fileExp.Trim();

         if (putInQueryMenu) UpdateLRUMenu(_queryMenu, fileExp(), SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY, "query", 20, false, 32);

         int32 atIndex = fileExp.IndexOf('@');
         if (atIndex >= 0)
         {
            if ((uint32) atIndex < fileExp.Length()) 
            {
               userExp = fileExp.Substring(atIndex+1);  // in case they entered a session ID
             
               // Since the user probably entered a user name instead of a
               // session ID, let's go down our user list and find any matching
               // names, and add their IDs to the search.
               if (HasRegexTokens(userExp()) == false) 
               {
                  // Only do this if there is at least one non-numeric digit in the string, though
                  bool nonNumericFound = false;
                  const char * check = userExp();
                  while(*check)
                  {
                     if ((*check != ',')&&((*check < '0')||(*check > '9')))
                     {
                        nonNumericFound = true;
                        break;
                     }
                     check++;
                  }
                  if (nonNumericFound) userExp = userExp.Prepend("*").Append("*"); 
               }
               MakeRegexCaseInsensitive(userExp);
               StringMatcher match(userExp());
               HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
               RemoteUserItem * next;
               while(iter.GetNextValue(next) == B_NO_ERROR) 
               {
                  if (match.Match(next->GetDisplayHandle())) 
                  { 
                     userExp += ",";
                     userExp += next->GetSessionID();
                  }
               }
            }

            if (atIndex > 0) fileExp = fileExp.Substring(0, atIndex);
                        else fileExp = "";  // i.e. "*"
         }

         // If there are regexp chars in the filename, use it verbatim;
         // otherwise add *'s around the edges to make it a substring search.
         if ((HasRegexTokens(fileExp()) == false)&&((userExp.Length() > 0)||(fileExp.Length() > 0))) fileExp = fileExp.Prepend("*").Append("*");

         // Don't allow slashes in the queries as that would screw things up
         fileExp.Replace('/', '?');
         userExp.Replace('/', '?');

         MakeRegexCaseInsensitive(fileExp);

         ClearResults();
         _currentQueryUserExp = (userExp.Length() > 0) ? userExp : String("*");
         _currentQueryFileExp = fileExp;
         for (uint32 qc=0; qc<_connections.GetNumItems(); qc++) _connections[qc]->Client()->StartQuery(_currentQueryUserExp(), _currentQueryFileExp());
      }
      else for (uint32 qc=0; qc<_connections.GetNumItems(); qc++) _connections[qc]->Client()->StopQuery();

      UpdateQueryEnabledStatus();
   }
}

void
ShareWindow ::
UpdateQueryEnabledStatus()
{
   _enableQueryButton->SetEnabled((IsConnected())&(!_queryEnabled));
   _disableQueryButton->SetEnabled((IsConnected())&(_queryEnabled));
}

void
ShareWindow ::
UpdateConnectStatus(bool titleToo)
{
   const char * sname = _serverEntry->Text();

   bool c = ((IsConnected())||(IsConnecting()));
   _connectMenuItem->SetEnabled(!c);
   if (sname[0] == '\0') sname = "???";
   _disconnectMenuItem->SetEnabled((c)||(AnyAutoReconnectPending()));

   _firewalled->SetMarked(NetClient()->GetFirewalled());

   if (titleToo) UpdateTitleBar();

   char buf[200];
   strcpy(buf, str(STR_CONNECT_TO));
   strncat(buf, sname, sizeof(buf)-1);
   buf[sizeof(buf)-1] = '\0';
   _connectMenuItem->SetLabel(buf);

   UpdateDownloadButtonStatus();
}

void
ShareWindow ::
UpdateTitleBar()
{
   // The title bar shows only the program name — connection state, results count,
   // shared-file count and the public/reachability address all live in the header
   // banner now.  A user-set custom window title still takes precedence.
   const String & custom = GetCustomWindowTitle();
   SetTitle((custom.Length() > 0) ? custom() : "HiShare");

   // Mirror the connection state into the modern header banner.
   if (_headerBanner)
   {
      const char * uname = (_userNameEntry && _userNameEntry->Text()[0]) ? _userNameEntry->Text() : "HiShare";
      // Count connection states so multi-server setups show an aggregate:
      // green dot only when every connection is up, amber when partial.
      uint32 numConnected = 0;
      String connectedName, tip;
      for (uint32 ci=0; ci<_connections.GetNumItems(); ci++)
      {
         ServerConnection * c = _connections[ci];
         if (c->IsConnected()) { numConnected++; if (connectedName.Length() == 0) connectedName = c->GetServerName(); }
         if (c->GetServerName().Length() > 0)
         {
            if (tip.Length() > 0) tip += "\n";
            tip += c->GetServerName();
            tip += c->IsConnected() ? "  \xE2\x9C\x93" : (c->IsConnecting() ? "  \xE2\x80\xA6" : "  \xE2\x9C\x97");  // ✓ / … / ✗
         }
      }

      // Green "Connected" as soon as any connection is live; amber "Connecting…" only
      // while actually establishing one and nothing is up yet; red otherwise.  (The old
      // "green only when EVERY connection is up" rule left the header stuck on amber
      // "Connecting…" whenever a configured connection was idle/down — e.g. a duplicate
      // skipped on purpose — even though nothing was connecting.  The per-server count is
      // in the subtitle and the ✓/…/✗ tooltip.)
      int state = (numConnected > 0) ? 2 : (IsConnecting() ? 1 : 0);
      String sub;
      char nbuf[128];
      if (numConnected > 1)
      {
         snprintf(nbuf, sizeof(nbuf), str(STR_HDR_CONNECTED_TO_N_SERVERS), (unsigned long) numConnected);
         sub = nbuf;
      }
      else if (numConnected == 1)  { snprintf(nbuf, sizeof(nbuf), str(STR_HDR_CONNECTED_TO_ONE), connectedName()); sub = nbuf; }
      else if (IsConnecting())     sub = str(STR_CONNECTING_TO_SERVER_DOTDOTDOT);
      else                         sub = str(STR_HDR_NOT_CONNECTED);
      _headerBanner->SetToolTip((_connections.GetNumItems() > 1) ? tip() : NULL);
      if ((NetClient())&&(_sharingEnabled)&&(GetFileSharingEnabled()))
      {
         char scbuf[64];
         const uint32 sc = GetLocalSharedFileCount();  // robust against a reconnecting primary reading 0
         snprintf(scbuf, sizeof(scbuf), str((sc == 1) ? STR_HDR_FILE_SHARED_SING : STR_HDR_FILES_SHARED_PLUR), (unsigned long)sc);
         sub += "   \xE2\x80\xA2  "; sub += scbuf;
      }
      if (_publicMappingStr.Length() > 0) { sub += "   \xE2\x80\xA2  "; sub += _publicMappingStr; }

      // When auto-detecting speed, show the best observed download/upload rates so far
      // (\xE2\x86\x93 = down arrow, \xE2\x86\x91 = up arrow).  They appear once real transfers give us data.
      if ((_autoDetectSpeed)&&((_measuredDownloadBps > 0)||(_measuredUploadBps > 0)))
      {
         char db[24]; GetByteSizeString((_measuredDownloadBps > 0) ? _measuredDownloadBps/8 : 0, db);
         char ub[24]; GetByteSizeString((_measuredUploadBps   > 0) ? _measuredUploadBps/8   : 0, ub);
         char spd[80]; snprintf(spd, sizeof(spd), "\xE2\x86\x93 %s/s   \xE2\x86\x91 %s/s", db, ub);
         sub += "   \xE2\x80\xA2  "; sub += spd;
      }
      _headerBanner->SetInfo(uname, sub(), state);
   }
   if (_connectToolButton)
      _connectToolButton->SetConnected(IsConnected() || IsConnecting(),
                                       (IsConnected() || IsConnecting()) ? str(STR_DISCONNECT) : str(STR_ST_CONNECT_BTN));

   UpdatePagingButtons();
}

void
ShareWindow ::
UpdateDownloadButtonStatus()
{
   _requestDownloadsButton->SetEnabled((IsConnected())&&(_resultsView->CurrentSelection() >= 0));
   _requestInfoButton->SetEnabled((IsConnected())&&(_resultsView->CurrentSelection() >= 0));

   bool deadTransfersPresent = false;
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *)_transferList->ItemAt(i);
      if (next->IsFinished())
      {
         deadTransfersPresent = true;
         break;
      }
   }
   _clearFinishedDownloadsButton->SetEnabled(deadTransfersPresent);
   _cancelTransfersButton->SetEnabled(_transferList->CurrentSelection() >= 0);
}

static int32
_QuitWatchdog(void *)
{
   // Safety net: main() exits via _exit(0) as soon as BApplication::Run() returns,
   // i.e. once teardown (settings save, port-unmapping, network/accept thread joins)
   // has finished.  If one of those joins stalls on a slow/unresponsive router or a
   // half-open socket, Run() never returns and the app would appear to "hang" after
   // its window has already closed.  This detached thread guarantees the process
   // exits regardless.  5s is ample for a healthy teardown, so it only ever fires on
   // a genuine stall.  Settings are already saved at the top of ~ShareWindow.
   snooze(5000000);
   fflush(NULL);
   _exit(0);
   return 0;
}

bool
ShareWindow ::
QuitRequested()
{
   if (_enableQuitRequester)
   {
      int numInProgress = 0;
      for (int i=_transferList->CountItems()-1; i>=0; i--)
      {
         ShareFileTransfer * next = (ShareFileTransfer *)_transferList->ItemAt(i);
         if ((next->IsFinished() == false)&&(next->IsHelper() == false)) numInProgress++;
      }
      
      if (numInProgress > 0)
      {
         char temp[512];
         sprintf(temp, str(STR_TRANSFERS_IN_PROGRESS_ARE_YOU_SURE_YOU_WANT_TO_QUIT), numInProgress);
         if ((new BAlert("HiShare", temp, str(STR_QUIT), str(STR_DONT_QUIT)))->Go()) return false;
      }
      be_app->PostMessage(B_QUIT_REQUESTED);
   }
   if (_idle)
   {
      _idle = false;
      BMessage msg(SHAREWINDOW_COMMAND_UNIDLE);
      MessageReceived(&msg);  // important to do this synchronously, so we can't just PostMessage()
   }

   // Arm the exit watchdog (once): guarantees the process terminates even if a
   // network/thread teardown stalls and BApplication::Run() never returns.
   static bool watchdogArmed = false;
   if (watchdogArmed == false)
   {
      watchdogArmed = true;
      thread_id wd = spawn_thread(_QuitWatchdog, "hishare quit watchdog", B_LOW_PRIORITY, NULL);
      if (wd >= 0) resume_thread(wd);
   }

   return true;
}


void 
ShareWindow ::
SendOnLogins()
{
   // execute the onLogin script, if any
   int numLines = _onLoginStrings.GetNumItems();
   for (int i=0; i<numLines; i++) SendChatText(_onLoginStrings[i], NULL);
}

void
ShareWindow ::
RemoveServerItem(const char * serverName, bool quiet)
{
   for (int i=_serverMenu->CountItems()-1; i>=0; i--) 
   {
      BMenuItem * item = _serverMenu->ItemAt(i);
      if (strcasecmp(item->Label(), serverName) == 0) 
      {
         if (quiet == false)
         { 
            String serverLabel(serverName);
            if (serverLabel.Length() > 90) serverLabel = serverLabel.Substring(0,90);
            char buf[256];
            sprintf(buf, str(STR_REMOVED_SERVER), serverLabel());
            LogMessage(LOG_INFORMATION_MESSAGE, buf);
         }
         _serverMenu->RemoveItem(i);
         delete item;
         return;
      }
   }
}

// The methods below are called by our ShareNetClient at the appropriate times.
void 
ShareWindow ::
SetConnectStatus(ServerConnection * conn, bool isConnecting, bool isConnected)
{
   if (conn == NULL) return;

   const bool wasConnected  = conn->IsConnected();
   const bool wasConnecting = conn->IsConnecting();

   if ((!wasConnected)&&(isConnected))
   {
      LogMessage(LOG_INFORMATION_MESSAGE, str(STR_CONNECTION_ESTABLISHED));

      AddServerItem(conn->GetServerName()(), false, 0);

      conn->Client()->SetUploadStats(CountUploadSessions(), _maxSimultaneousUploadSessions, true);

      if (_queryOnConnect.Length() > 0)
      {
         SetQuery(_queryOnConnect());
         _queryOnConnect = "";  // we only want to do this once!
      }
      // If a query is already live, subscribe this (re)connected server to it too.
      else if (_queryEnabled) conn->Client()->StartQuery(_currentQueryUserExp(), _currentQueryFileExp());
   }
   else if ((!wasConnecting)&&(isConnecting)) LogMessage(LOG_INFORMATION_MESSAGE, str(STR_CONNECTING_TO_SERVER_DOTDOTDOT));
   else if ((isConnecting == false)&&(isConnected == false))
   {
           if (wasConnected)  LogMessage(LOG_ERROR_MESSAGE, str(STR_YOU_ARE_NO_LONGER_CONNECTED_TO_THE_MUSCLE_SERVER));
      else if (wasConnecting) LogMessage(LOG_ERROR_MESSAGE, str(STR_CONNECTION_TO_SERVER_FAILED));
   }

   conn->SetConnectState(isConnecting, isConnected);

   // If no connection is left, clear the whole display (single-connection
   // behaviour, unchanged); otherwise a dropped connection takes just its
   // own users - and thus their results - with it.
   if (IsConnected() == false)
   {
      ClearUsers();
      SetQueryEnabled(false);
   }
   else if ((wasConnected)&&(isConnected == false)) RemoveUsersForConnection(conn);

   if (wasConnected != isConnected) PublishRecommendedServers();

   UpdateConnectStatus(true);
   UpdateQueryEnabledStatus();
}


String
ShareWindow ::
MakeUserKey(ServerConnection * conn, const char * sessionID) const
{
   char buf[32];
   sprintf(buf, "%ld:", conn ? (long) conn->GetConnID() : -1L);
   String key = buf;
   key += sessionID;
   return key;
}

RemoteUserItem *
ShareWindow ::
FindUserBySessionID(const char * sessionID) const
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++)
   {
      RemoteUserItem * user;
      if (_users.Get(MakeUserKey(_connections[i], sessionID)(), user) == B_NO_ERROR) return user;
   }
   return NULL;
}

ServerConnection *
ShareWindow ::
FindConnectionForSessionID(const char * sessionID) const
{
   const RemoteUserItem * user = FindUserBySessionID(sessionID);
   return user ? user->GetConn() : NULL;
}

ServerConnection *
ShareWindow ::
AddConnection(const char * optServerName)
{
   if (_connections.GetNumItems() >= MAX_SERVER_CONNECTIONS) return NULL;

   ServerConnection * conn = new ServerConnection(_nextConnID++, _shareDir, (_acceptThread.GetPort() > 0) ? (int32)_acceptThread.GetPort() : -1);
   if (optServerName) conn->SetServerName(optServerName);

   // A fresh connection's client carries its default identity; inherit the current
   // local name/status from the primary so a connection added at runtime logs in as
   // us, not as the client default ("binky").  (NetClient() is NULL for the very
   // first connection, which is fine — it gets named when the profile loads.)
   ShareNetClient * primaryClient = NetClient();  // the head, before we append the new one
   if (primaryClient)
   {
      conn->Client()->SetLocalUserName(primaryClient->GetLocalUserName());
      conn->Client()->SetLocalUserStatus(primaryClient->GetLocalUserStatus());
   }

   _connections.AddTail(conn);
   AddHandler(conn->Client());
   return conn;
}

void
ShareWindow ::
RemoveConnection(ServerConnection * conn)
{
   if ((conn == NULL)||(_connections.IndexOf(conn) < 0)||(_connections.GetNumItems() <= 1)) return;

   ResetAutoReconnectState(conn, true);
   conn->Client()->DisconnectFromServer();

   // Transfers bound to this connection can no longer restart or send
   // connect-backs through it: abort the live ones and unbind them all.
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      if (next->GetConn() == conn)
      {
         if (next->IsFinished() == false) next->AbortSession(true, true);
         next->SetConn(NULL);
      }
   }

   RemoveUsersForConnection(conn);

   RemoveHandler(conn->Client());
   (void) _connections.RemoveFirstInstanceOf(conn);
   delete conn;

   UpdateConnectStatus(true);
}

void
ShareWindow ::
UpdateServerColumnVisibility()
{
   const bool multi = (GetConnectionCount() > 1);

   // Users list: fixed column #7 ("Server").
   if (_usersView)
   {
      CLVColumn * col = _usersView->ColumnAt(7);
      if ((col)&&(col->IsShown() != multi)) col->SetShown(multi);
   }

   // Results list: flip the attribute column through the standard toggle path,
   // so the Attributes menu item and saved settings stay consistent.
   BMenuItem * mi;
   if ((_attribMenuItems.Get(FILE_OWNER_SERVER_NAME, mi) == B_NO_ERROR)&&(mi->IsMarked() != multi))
   {
      BMessage tmsg(SHAREWINDOW_COMMAND_TOGGLE_COLUMN);
      tmsg.AddString("attrib", FILE_OWNER_SERVER_NAME);
      PostMessage(&tmsg);
   }
}

void
ShareWindow ::
RemoveUsersForConnection(ServerConnection * conn)
{
   // Collect the session IDs first: RemoveUser() mutates _users while we iterate.
   Queue<String> doomed;
   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * next;
   while(iter.GetNextValue(next) == B_NO_ERROR) if (next->GetConn() == conn) (void) doomed.AddTail(next->GetSessionID());
   for (uint32 i=0; i<doomed.GetNumItems(); i++) RemoveUser(conn, doomed[i]());
}

void
ShareWindow ::
PutUser(ServerConnection * conn, const char * sessionID, const char * userName, const char * hostName, int port, bool * isBot, uint64 installID, const char * client, bool * supportsPartialHash, const String * keyFingerprint, bool * supportsRanges, bool * supportsFileMD5)
{
   const String userKey = MakeUserKey(conn, sessionID);
   bool addName = true;
   RemoteUserItem * user;
   if (_users.Get(userKey(), user) == B_NO_ERROR)
   {
      if ((userName == NULL)||(strcmp(userName, user->GetDisplayHandle()) == 0)) addName = false;  // no change needed!
      else
      {
         BMessage removeOld(PrivateChatWindow::PRIVATE_WINDOW_REMOVE_USER);
         removeOld.AddString("id", user->GetSessionID());
         SendToPrivateChatWindows(removeOld, NULL);
      }
   }
   else
   {
      user = new RemoteUserItem(this, sessionID);
      user->SetConn(conn);
      _users.Put(user->GetUserKey(), user);
      _usersView->AddItem(user);
      _usersView->SortItems();
   }
   bool wasReadyForRestart = ((user->GetInstallID() > 0)&&((user->GetPort() > 0)||(user->GetFirewalled())));
   if (userName)
   {
      // A peer that published an empty "name" node (e.g. a client whose user cleared
      // their name) must not show up as a blank row: fall back to the Anonymous label.
      String disp = SubstituteLabelledURLs(userName).Trim();
      if (disp.Length() > 0) user->SetHandle(userName, disp());
      else                   user->SetHandle(str(STR_ANONYMOUS), str(STR_ANONYMOUS));
   }
   if (hostName) user->SetHostName(hostName);
   if (port >= 0) user->SetPort(port);
   if (isBot) user->SetIsBot(*isBot);
   if ((installID > 0)&&(user->GetInstallID() == 0)) user->SetInstallID(installID);
   if (client) user->SetClient(client, SubstituteLabelledURLs(client).Trim()());
   if (supportsPartialHash) user->SetSupportsPartialHash(*supportsPartialHash);
   if (keyFingerprint) user->SetKeyFingerprint(*keyFingerprint);
   if (supportsRanges) user->SetSupportsRanges(*supportsRanges);
   if (supportsFileMD5) user->SetSupportsFileMD5(*supportsFileMD5);

   bool isReadyForRestart = ((user->GetInstallID() > 0)&&((user->GetPort() > 0)||(user->GetFirewalled())));

   if ((wasReadyForRestart == false)&&(isReadyForRestart)) RestartDownloadsFor(user);

   if (addName)
   {
      BMessage msg(PrivateChatWindow::PRIVATE_WINDOW_ADD_USER);
      msg.AddString("id", user->GetSessionID());
      msg.AddString("name", user->GetDisplayHandle());
      SendToPrivateChatWindows(msg, user);
   }
}

// Goes through the list of transfers, and any transfers that are non-finished downloads from
// the same installID as (user), we'll restart at (user)'s new IP address.
void 
ShareWindow ::
RestartDownloadsFor(const RemoteUserItem * user, const ShareFileTransfer * optOnlyThis)
{
   ServerConnection * userConn = user->GetConn() ? user->GetConn() : PrimaryConnection();
   ShareNetClient * nc = userConn ? userConn->Client() : NetClient();

   // Save any active, pending, or errored-out downloads; maybe we can continue them later.
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      uint64 nrid = next->GetRemoteInstallID();

      // Later sessions have higher IDs.  So this one still tries to reach a session that is gone.
      const bool isOutdated = (((next->IsConnecting())||(next->IsAccepting()))&&(next->GetConn() == userConn)&&
                               (atoi(user->GetSessionID()) > atoi(next->GetRemoteSessionID())));
      if (((optOnlyThis == NULL)||(optOnlyThis == next))&&
          ((nrid > 0)&&(nrid == user->GetInstallID()))&&
          (next->IsUploadSession() == false)&&
          (next->IsHelper() == false)&&
          (next->IsConnected() == false)&&
          ((next->IsConnecting() == false)||(isOutdated))&&
          ((next->ErrorOccurred())||(isOutdated))&&
          (next->SetLocalSessionID(nc->GetLocalSessionID()) == B_NO_ERROR)&&
          (SetupNewDownload(user, next, next->IsAcceptSession()) == B_NO_ERROR)) next->RestartSession();
   }
   DequeueTransferSessions();
}

void
ShareWindow ::
SetUserBandwidth(ServerConnection * conn, const char * sessionID, const char * label, uint32 bps)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->SetBandwidth(label, bps);
}

void
ShareWindow ::
SetUserStatus(ServerConnection * conn, const char * sessionID, const char * status)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->SetStatus(status, SubstituteLabelledURLs(status).Trim()());
}

void
ShareWindow ::
SetUserUploadStats(ServerConnection * conn, const char * sessionID, uint32 cur, uint32 max)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->SetUploadStats(cur, max);
}

void
ShareWindow ::
SetUserIsFirewalled(ServerConnection * conn, const char * sessionID, bool fw)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->SetFirewalled(fw);
}

void
ShareWindow ::
SetUserFileCount(ServerConnection * conn, const char * sessionID, int32 fc)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->SetNumSharedFiles(fc);
}

void 
ShareWindow ::
RemoveUser(ServerConnection * conn, const char * sessionID)
{
   (void) conn;  // phase 1: threaded through but not yet used
   RemoteUserItem * user;
   if (_users.Remove(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR)
   {
      // Any downloads who are awaiting callbacks from this user might as well forget it now
      // he can't get the message and call us back if he's left the server!
      for (int i=_transferList->CountItems()-1; i>=0; i--)
      {
         ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
         if ((next->IsAccepting())&&(strcmp(next->GetRemoteSessionID(), sessionID) == 0)) next->AbortSession(true, true);
      }
   
      _usersView->RemoveItem(user);
      BMessage msg(PrivateChatWindow::PRIVATE_WINDOW_REMOVE_USER);
      msg.AddString("id", user->GetSessionID());
      SendToPrivateChatWindows(msg, NULL);
      delete user;
   }
}

void
ShareWindow ::
SendToPrivateChatWindows(BMessage & msg, const RemoteUserItem * matchesItem) 
{
   HashtableIterator<PrivateChatWindow *, String> iter = _privateChatWindows.GetIterator();
   PrivateChatWindow * next;
   while(iter.GetNextKey(next) == B_NO_ERROR) 
   {
      String * filter = iter.GetNextValue();  // don't inline this!
      if ((matchesItem == NULL)||(MatchesUserFilter(matchesItem, filter->Cstr()))) next->PostMessage(&msg);
   }
}

void 
ShareWindow ::
PutResult(ServerConnection * conn, const char * sessionID, const char * fileName, bool isFirewalled, const MessageRef & fileInfo)
{
   PutUser(conn, sessionID, NULL, NULL, -1, NULL, 0, NULL, NULL);  // make sure the RemoteUserItem is present!
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR)
   {
      user->SetFirewalled(isFirewalled);
      user->PutFile(fileName, fileInfo);
   }
}

void
ShareWindow ::
DownloadAllResults(const char * optUserName)
{
   int32 numItems = _resultsView->CountItems();
   if (numItems > 0)
   {
      _resultsView->Select(0, numItems-1);
      if (optUserName)
      {
         for (int32 i=0; i<numItems; i++) if (strcmp(((RemoteFileItem *)_resultsView->ItemAt(i))->GetOwner()->GetDisplayHandle(), optUserName)) _resultsView->Deselect(i);
      }
      PostMessage(SHAREWINDOW_COMMAND_BEGIN_DOWNLOADS);
   }
}

void 
ShareWindow ::
RemoveResult(ServerConnection * conn, const char * sessionID, const char * fileName)
{
   (void) conn;  // phase 1: threaded through but not yet used
   RemoteUserItem * user;
   if (_users.Get(MakeUserKey(conn, sessionID)(), user) == B_NO_ERROR) user->RemoveFile(fileName);
}

void 
ShareWindow ::
ClearResults()
{
   _resultsView->MakeEmpty();  // for efficiency
   for (int i=_resultsPages.GetNumItems()-1; i>=0; i--) delete _resultsPages[i];
   _resultsPages.Clear();
   SwitchToPage(0);
      
   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * next;
   while(iter.GetNextValue(next) == B_NO_ERROR) next->ClearFiles();
   _bytesShown = 0LL;
   UpdateTitleBar();
}

void
ShareWindow ::
FileTransferConnected(ShareFileTransfer * who)
{
   _idleSendPending = false;
   RefreshTransferItem(who);
   UpdateDownloadButtonStatus();
}

void
ShareWindow ::
BeginBatchFileResultUpdate()
{
   // empty
}

void
ShareWindow ::
EndBatchFileResultUpdate()
{
   int tempSize = _tempAddList.CountItems();
   if (tempSize > 0)
   {
      BList addToDisplay;

      uint32 addPage = 0;
      for (int i=0; i<tempSize; i++)
      {
         if (addPage >= _resultsPages.GetNumItems()) _resultsPages.AddTail(new Hashtable<RemoteFileItem *, bool>);
         Hashtable<RemoteFileItem *, bool> * table = _resultsPages[addPage];
         if (table->GetNumItems() >= _pageSize)
         {
            addPage++;  // allocate a new page on the next loop-through
            i--;        // then do this same item again
         }
         else
         {
            RemoteFileItem * nextItem = (RemoteFileItem *) _tempAddList.ItemAt(i);
            table->Put(nextItem, nextItem);
            if (addPage == _currentPage) addToDisplay.AddItem(nextItem);
         }
      }

      AddResultsItemList(addToDisplay);
      UpdateTitleBar();
      _tempAddList.MakeEmpty();
   }
}


void
ShareWindow ::
AddResultsItemList(const BList & list)
{
   if (list.CountItems() > 0)
   {
      DisableUpdates();
         _resultsView->AddList((BList *)&list);
         SortResults();
      EnableUpdates();
   }
}

void
ShareWindow ::
FileTransferDisconnected(ShareFileTransfer * who)
{
   // Uploads we just immediately get rid of, downloads
   // stick around till the user removes them.
   if ((who->IsUploadSession())||((_autoClearCompletedDownloads->IsMarked())&&(who->ErrorOccurred() == false)))
   {
      // Can't just delete it here because it is calling
      // me!  So I'll send myself a message to do it later
      BMessage msg(SHAREWINDOW_COMMAND_REMOVE_SESSION);
      msg.AddPointer("who", who);
      PostMessage(&msg);
   }
   else 
   {
      DequeueTransferSessions();
      RefreshTransferItem(who);
   }

   UpdateDownloadButtonStatus();

   // Don't send the idle chat string quite yet -- it may be that someone connects again
   // in the next few seconds (i.e. someone who is downloading things one per box).  Instead,
   // I set a flag, and if nothing has happened by the next moribund-connection check, 
   // I'll send the /onidle string then.
   if ((_onIdleString.Length() > 0)&&(CountActiveSessions(true, NULL) == 0)&&(CountActiveSessions(false, NULL) == 0)) _idleSendPending = true;
}


const char * 
ShareWindow ::
GetFileCellText(const RemoteFileItem * item, int32 columnIndex) const
{
   return ((ShareColumn *)_resultsView->ColumnAt(columnIndex))->GetFileCellText(item);
}

const BBitmap *
ShareWindow ::
GetBitmap(const RemoteFileItem * item, int32 /*columnIndex*/) const
{
   const BBitmap * bmp = NULL;

   // if the item supplies one, return it
   if ((bmp = ((RemoteFileItem *)item)->GetIcon()) != NULL) return bmp;
   
   // Formerly, the only bitmap supported was the MIME type icon
   const char * mimeString;
   if (item->GetAttributes().FindString("beshare:Kind", &mimeString) == B_NO_ERROR)
   {
      ShareMIMEInfo * mi;
      if (_mimeInfos.Get(mimeString, mi) == B_NO_ERROR) bmp = mi->GetIcon();
   }
   return bmp ? bmp : &_defaultBitmap;
}

const BBitmap *
ShareWindow ::
GetBitmap(const char * mimeString)
{
   ShareMIMEInfo * mi = mimeString ? CacheMIMETypeInfo(mimeString) : NULL;
   const BBitmap * bmp = mi ? mi->GetIcon() : NULL;
   return bmp ? bmp : &_defaultBitmap;
}

ShareMIMEInfo *
ShareWindow ::
CacheMIMETypeInfo(const char * mimeString)
{
   ShareMIMEInfo * ret;
   if (_mimeInfos.Get(mimeString, ret) == B_ERROR)
   {
      const char * label = mimeString;
      char buf[B_MIME_TYPE_LENGTH];
      BMimeType mt(mimeString);
      if ((mt.InitCheck()==B_NO_ERROR)&&(mt.GetShortDescription(buf) == B_NO_ERROR)) label = buf;

      ShareMIMEInfo * newInfo = new ShareMIMEInfo(label, mimeString);
      _mimeInfos.Put(newInfo->GetMIMEString(), newInfo);
      _emptyMimeInfos.Put(newInfo, true);   // because it's not in the menu yet (it goes there when we have something to put in it)
      ret = newInfo;
   }
   return ret;
}

void
ShareWindow :: 
AddFileItem(RemoteFileItem * item)
{
   MASSERT(item, "AddFileItem:  no item!?");
   _tempAddList.AddItem(item);

   const Message & attrs = item->GetAttributes();
   ShareMIMEInfo * optMimeInfo = NULL;
   const char * mimeString = NULL;
   if (attrs.FindString("beshare:Kind", &mimeString) == B_NO_ERROR) optMimeInfo = CacheMIMETypeInfo(mimeString);

   int64 s;
   if (attrs.FindInt64("beshare:File Size", &s) == B_NO_ERROR) _bytesShown += s;

   MessageFieldNameIterator iter = attrs.GetFieldNameIterator();
   const String * next;
   while((next = iter.GetNextFieldName()) != NULL) CreateColumn(optMimeInfo, next->Cstr(), true);
}



void
ShareWindow ::
CreateColumn(ShareMIMEInfo * optMimeInfo, const char * attrName, bool remote)
{
   if (_columns.ContainsKey(attrName) == false) 
   {
      const char * label = attrName;
      int type = ShareColumn::ATTR_MISC;

      if ((remote == false)&&(attrName[0] == SPECIAL_COLUMN_CHAR))
      {
         type = attrName[1]-'0';
         label += 2;
      }
      else
      {
         if (strncmp(attrName, "besharez:", 9) == 0) return; //ignore this attribute
         if (strncmp(attrName, "beshare:", 8) == 0)
         {
            // A BeShare var; handle these a bit differently  
            label += 8;
                 if (strcmp(label, "Kind")     ==0) label = str(STR_KIND);       // hacked-in language support :^P
            else if (strcmp(label, "File Size")==0) label = str(STR_FILE_SIZE);
            else if (strcmp(label, "Modification Time")==0) label = str(STR_MODIFICATION_TIME);
            else if (strcmp(label, "Path")==0)    label = str(STR_PATH);
            optMimeInfo = NULL;   // these vars are not type specific
         }
         else
         {
            // It's a genuine attribute; try to find a better name for it
            if (optMimeInfo) 
            {
               const char * desc = optMimeInfo->GetAttributeDescription(attrName);
               if (desc) label = desc;
            }
         }
      }

      // Default width: at least 80px, but always wide enough that the (translated)
      // header label isn't truncated to "…" (accounts for cell padding + sort arrow).
      float colW = 80.0f;
      float labelW = be_plain_font->StringWidth(label) + 34.0f;
      if (labelW > colW) colW = labelW;
      ShareColumn * column = new ShareColumn(type, attrName, label, colW);
      _columns.Put(column->GetAttributeName(), column);

      BMessage * msg = new BMessage(SHAREWINDOW_COMMAND_TOGGLE_COLUMN);
      msg->AddString("attrib", column->GetAttributeName());
      BMenuItem * mi = new BMenuItem(column->GetLabel(), msg, 0);

      if (optMimeInfo) 
      {
         if (_emptyMimeInfos.ContainsKey(optMimeInfo))
         {
            if (_firstUserDefinedAttribute)
            {
               _attribMenu->AddSeparatorItem();
               _firstUserDefinedAttribute = false;
            }
            _attribMenu->AddItem(optMimeInfo);    // only add it to our menu when it finally gets something to hold
            _emptyMimeInfos.Remove(optMimeInfo);  // now the BMenu is responsible for deleting it
         }
         optMimeInfo->AddItem(mi);
      }
      else _attribMenu->AddItem(mi);

      _attribMenuItems.Put(column->GetAttributeName(), mi);
      if (_activeAttribs.ContainsKey(attrName)) PostMessage(msg);
   }
}


void
ShareWindow :: RemoveFileItem(RemoteFileItem * item)
{
   int64 s;
   if (item->GetAttributes().FindInt64("beshare:File Size", &s) == B_NO_ERROR) _bytesShown -= s;

   for (int i=_resultsPages.GetNumItems()-1; i>=0; i--)
   {
      Hashtable<RemoteFileItem *, bool> * nextTable = _resultsPages[i];
      if (nextTable->Remove(item) == B_NO_ERROR)
      {
         if (i == (int)_currentPage) _resultsView->RemoveItem(item);
         if (nextTable->GetNumItems() == 0)
         { 
            _resultsPages.RemoveItemAt(i);
            delete nextTable;
                 if (i < (int)_currentPage) _currentPage--;
            else if (i == (int)_currentPage) SwitchToPage(((int)_currentPage)-1);
         }
         break;
      }
   }
}

void
ShareWindow ::
SwitchToPage(int page)
{
   int numPages = _resultsPages.GetNumItems();
   if (page >= numPages) page = numPages-1;
   if (page < 0) page = 0;
   _currentPage = (uint32) page;

   _resultsView->MakeEmpty();

   if (numPages > 0)
   {
      Hashtable<RemoteFileItem *, bool> * table = _resultsPages[page];
      HashtableIterator<RemoteFileItem *, bool> iter = table->GetIterator();
      RemoteFileItem * next;
      BList tempList(table->GetNumItems());
      while(iter.GetNextKey(next) == B_NO_ERROR) tempList.AddItem(next);
      AddResultsItemList(tempList);
   }
   UpdateTitleBar();
}

void
ShareWindow ::
RefreshTransferItem(ShareFileTransfer * item)
{
   // Gotta call DrawItem() directly, since InvalidateItem() causes flicker
   item->DrawItem(_transferList, _transferList->ItemFrame(_transferList->IndexOf(item)), true);
   _transferList->Flush();
}


void
ShareWindow ::
RefreshFileItem(RemoteFileItem * item)
{
   for (int i=_resultsPages.GetNumItems()-1; i>=0; i--)
   {
      if (_resultsPages[i]->ContainsKey(item))
      {
         if (i == (int)_currentPage) _resultsView->InvalidateItem(_resultsView->IndexOf(item));
         break;
      }
   }
}

void
ShareWindow ::
RefreshUserItem(RemoteUserItem * item)
{
   _usersView->InvalidateItem(_usersView->IndexOf(item));
   _usersView->SortItems();
}

void
ShareWindow ::
RefreshTransfersFor(RemoteUserItem * user)
{
   for (int i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * next = (ShareFileTransfer *) _transferList->ItemAt(i);
      if ((user == NULL)||(strcmp(next->GetRemoteSessionID(), user->GetSessionID()) == 0)) 
      {
         next->UpdateRemoteUserName();
         RefreshTransferItem(next);
      }
   }
}


int
ShareWindow ::
CompareFunc(const CLVListItem* item1, const CLVListItem* item2, int32 sortKey)
{
   return ((RemoteFileItem *)item1)->Compare(((RemoteFileItem *)item2), sortKey);  
}

int ShareWindow ::
UserCompareFunc(const CLVListItem * i1, const CLVListItem * i2, int32 sortKey)
{
   return ((const RemoteUserItem *) i1)->Compare((const RemoteUserItem *)i2, sortKey);
}

int 
ShareWindow ::
Compare(const RemoteFileItem * rf1, const RemoteFileItem * rf2, int32 sortKey) const
{
   return ((const ShareColumn *)_resultsView->ColumnAt(sortKey))->Compare(rf1, rf2);
}


void 
ShareWindow ::
ResetLayout()
{
   _mainSplit->SetSwapped(false);
   _resultsTransferSplit->SetSwapped(false);
   _chatUsersSplit->SetSwapped(false);

   _mainSplit->SetAlignment(B_HORIZONTAL);
   _resultsTransferSplit->SetAlignment(B_VERTICAL);
   _chatUsersSplit->SetAlignment(B_VERTICAL);

   _resultsTransferSplit->SetBarPosition(BPoint(_resultsTransferSplit->Bounds().Width()*0.75f, _resultsTransferSplit->Bounds().Height()*0.75f));
   _chatUsersSplit->SetBarPosition(BPoint(_chatUsersSplit->Bounds().Width()*0.78f, _chatUsersSplit->Bounds().Height()*0.78f));

#ifdef SAVE_BEOS
   const float mainPos = 0.75f;
#else
   const float mainPos = 0.5f;
#endif
   _mainSplit->SetBarPosition(BPoint(_mainSplit->Bounds().Width()*0.5f,_mainSplit->Bounds().Height()*mainPos));
}

// Pattern matching for BGA's tab-completion
int 
ShareWindow :: 
MatchUserName(const char * un, String & result, const char * optMatchFilter) const
{
   int matchCount = 0;
   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * next;
   while(iter.GetNextValue(next) == B_NO_ERROR)
   {
      String userName(next->GetDisplayHandle());
      userName = userName.ToLowerCase().Trim();
      if (((optMatchFilter == NULL)||(MatchesUserFilter(next, optMatchFilter)))&&(userName.StartsWith(un)))
      {
         matchCount++;
         if (matchCount == 1) 
         {
            result = next->GetDisplayHandle();
         }
         else
         {
            // oops!  Several matches!  Chop any chars out of (result) that aren't in both names!
            String temp(result); 
            temp = temp.ToLowerCase();
            for (uint32 i=0; i<temp.Length(); i++)
            {
               // Gotta compare with case-insensitivity, while maintaining the correct case
               if (temp()[i] != userName()[i])
               {
                  result = result.Substring(0, i);
                  break;
               }
            }
         }
      }
   }
   return matchCount;
}


status_t
ShareWindow ::
DoTabCompletion(const char * origText, String & returnCompletedText, const char * optMatchFilter) const
{
   // Do it all in lower case, for case insensitivity
   String text(origText);
   text = text.ToLowerCase();

   // Compile a list of pointers to beginnings-of-words in the user's chat string
   Queue<const char *> words;
   bool inSpace = true;
   const char * next = text();
   while(*next)
   {
      if (inSpace)
      {
         if ((*next != ' ')&&(*next != '\t'))
         {
            words.AddTail(next);
            inSpace = false;
         }
      }
      else if ((*next == ' ')||(*next == '\t')) inSpace = true;
 
      next++;
   }
         
   // Now try matching, starting with the last word.
   // If no match is found, try the last two words, and so on.
   const char * startAt = NULL, * backupStartAt = NULL;
   String matchString, backupMatchString;
   for (int i=words.GetNumItems()-1; i>=0; i--)
   {
      const char * matchAt = words[i];
      String resultName;
      int numMatches = MatchUserName(words[i], resultName, optMatchFilter); 
      if (numMatches == 1)
      {
         matchString = resultName;  // found a unique match!  We're done!
         startAt = matchAt;
         break;
      }
      else if (numMatches > 1)
      {
         backupMatchString = resultName;  // found several matches; keep trying for a single
         backupStartAt = matchAt;         // but we'll use this if nothing else
      }
      matchString.Prepend(" ");
   }

   if (startAt == NULL)
   {
      startAt = backupStartAt;
      matchString = backupMatchString;
      if (startAt) DoBeep(SYSTEM_SOUND_AUTOCOMPLETE_FAILURE);  // remind the user that this isn't a full match
   }
   if (startAt)
   {
      returnCompletedText = origText;
      returnCompletedText = returnCompletedText.Substring(0, startAt-text());
      returnCompletedText += matchString;
      return B_NO_ERROR;
   }
   return B_ERROR;
}

bool
ShareWindow ::
GetFirewalled() const
{
   return NetClient()->GetFirewalled();
}

status_t
ShareWindow ::
ParseUserTargets(const char * text, Hashtable<RemoteUserItem *, String> & sendTo, String & setTargetStr, String & setRestOfString)
{
   StringTokenizer wholeStringTok(text, " ");
   String restOfString2(wholeStringTok.GetRemainderOfString());  // store this for later full-name matching
   restOfString2.Replace(CLUMP_CHAR, ' ');
   const char * w2 = wholeStringTok.GetNextToken();
   if (w2)
   {
      setTargetStr = w2;
      setTargetStr.Replace(CLUMP_CHAR, ' ');
      w2 = setTargetStr();

      setRestOfString = wholeStringTok.GetRemainderOfString();

      // Compile setTargetStr into a list of comma-separated clauses...
      StringTokenizer tok(w2, ",");
      Queue<String> clauses;
      const char * next;
      while((next = tok.GetNextToken()) != NULL) clauses.AddTail(String(next).Trim());

      // Now, for each clause, we first want to see if it is a session ID.
      // session ID has priority over other ID methods, as it disallows 'imposters'.
      for (int i=clauses.GetNumItems()-1; i>=0; i--)
      {
         RemoteUserItem * user = FindUserBySessionID(clauses[i]());
         if (user)
         {
            sendTo.Put(user, setRestOfString);
            clauses.RemoveItemAt(i);
         }
      }

      // Any clauses still left over, we will try to match against the user names.
      for (int j=clauses.GetNumItems()-1; j>=0; j--)
      {
         String tstr(clauses[j]);
         tstr.Trim();
         MakeRegexCaseInsensitive(tstr);
         StringMatcher sm(tstr());
         
         bool foundMatches = false;
         RemoteUserItem * user;
         HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
         while(iter.GetNextValue(user) == B_NO_ERROR)
         {
            String userName = String(user->GetDisplayHandle()).Trim();
            if ((userName.Length() > 0)&&(sm.Match(userName())))
            {
               sendTo.Put(user, setRestOfString);
               foundMatches = true;
            }
         }
         if (foundMatches) clauses.RemoveItemAt(j);
      }
     
      // If we *still* haven't found any matches, try a full-string match.
      // This way, we can support tab-completed names with spaces.
      if (sendTo.GetNumItems() == 0)
      {
         RemoteUserItem * user;
         HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
         while(iter.GetNextValue(user) == B_NO_ERROR)
         {
            String userName = String(user->GetDisplayHandle()).Trim();
            if ((userName.Length() > 0)&&(restOfString2.StartsWith(userName))&&(restOfString2.Substring(userName.Length()).StartsWith(" ")))
            {
               // Match this name!
               sendTo.Put(user, restOfString2.Substring(strlen(user->GetDisplayHandle())).Trim());
               setTargetStr = user->GetDisplayHandle();
            }
         }
      }
      return B_NO_ERROR;
   }
   else return B_ERROR;
}


void
ShareWindow ::
SendOutMessageOrPing(const String & text, ChatWindow * optEchoTo, bool isPing)
{
   String targetStr, restOfString;
   Hashtable<RemoteUserItem *, String> sendTo;
   if (ParseUserTargets(text()+(isPing ? 6 : 5), sendTo, targetStr, restOfString) == B_NO_ERROR)
   {
      if (sendTo.GetNumItems() > 0) 
      { 
         String pinging;
         HashtableIterator<RemoteUserItem *, String> iter = sendTo.GetIterator();
         RemoteUserItem * user;
         bool first = true;
         bool showAllTargets = (optEchoTo ? optEchoTo : this)->ShowMessageTargets();
         while(iter.GetNextKey(user) == B_NO_ERROR)
         {
            const char * sendText = iter.GetNextValue()->Cstr();
            const char * sid = user->GetSessionID();

            // Targeted messages go through the target user's own server connection.
            ShareNetClient * unc = user->GetConn() ? user->GetConn()->Client() : NetClient();
            if (isPing)
            {
               unc->SendPing(sid);
               if (pinging.Length() > 0) pinging += ", ";
               pinging += sid;
            }
            else unc->SendChatMessage(user->GetSessionID(), sendText);

            if ((isPing == false)&&((showAllTargets)||(first))) LogMessage(LOG_LOCAL_USER_CHAT_MESSAGE, sendText, user->GetSessionID(), NULL, (isPing==false), optEchoTo);
            first = false;
         }
         if (isPing)
         {
            pinging = pinging.Prepend(str(STR_SENT_PING_REQUEST_TO));
            LogMessage(LOG_INFORMATION_MESSAGE, pinging(), NULL, NULL, false, optEchoTo);
         }
         else _lastPrivateMessageTarget = targetStr;
      }
      else 
      { 
         String temp(str(STR_UNKNOWN_USER));
         temp += targetStr;
         if (isPing == false)
         {
            temp += str(STR_MESSAGE);
            temp += restOfString;
            temp += str(STR_NOT_SENT);
         }
         LogMessage(LOG_ERROR_MESSAGE, temp(), NULL, NULL, false, optEchoTo);
      }
   }
   else LogMessage(LOG_ERROR_MESSAGE, str(STR_NO_TARGET_USER_SPECIFIED_IN_MSG), NULL, NULL, false, optEchoTo);
}


void 
ShareWindow ::
LogPattern(const char * preamble, const String & pattern, ChatWindow * optEchoTo)
{
   String iStr(preamble);
   if (pattern.Length() > 0) iStr += pattern;
   else
   {
      iStr += "(";
      iStr += str(STR_DISABLED);
      iStr += ")";
   }
   LogMessage(LOG_INFORMATION_MESSAGE, iStr(), NULL, NULL, false, optEchoTo);
}

void 
ShareWindow ::
LogRateLimit(const char * preamble, uint32 limit, ChatWindow * optEchoTo)
{
   String iStr(preamble);
   if (limit > 0)
   {
      char buf[64]; sprintf(buf, " %lu ", (long unsigned int) limit);
      iStr += buf;
      iStr += str(STR_TOKEN_BYTES_PER_SECOND);
   }
   else 
   {
      iStr += " (";
      iStr += str(STR_NO_LIMIT);
      iStr += ")";
   }
   LogMessage(LOG_INFORMATION_MESSAGE, iStr(), NULL, NULL, false, optEchoTo);
}

String 
ShareWindow :: 
GetQualifiedSharedFileName(const String & name) const
{
   if (NetClient()->GetLocalSessionID()[0])
   {
      entry_ref er = NetClient()->FindSharedFile(name());
      if (BEntry(&er).Exists())
      {
         String ret(name);
         ret += "@";
         ret += NetClient()->GetLocalSessionID();
         return ret;
      }
   }
   return name;
}

status_t
ShareWindow :: 
ExpandAlias(const String & text, String & retStr) const
{
   return _aliases.Get(text, retStr);
}

void
ShareWindow ::
SendChatText(const String & t, ChatWindow * optEchoTo)
{
   const String * text = &t;  // point to the string we will use; in the common case it's the passed-in one.
   String altText;

   String lowerText = text->ToLowerCase();
   if (lowerText.StartsWith("/action ")) 
   {
      altText = text->Substring(8).Prepend("/me ");
      text = &altText;  // oops, we'll use the alternate string instead
      lowerText = text->ToLowerCase();
   }

        if (lowerText.StartsWith("/msg ")) SendOutMessageOrPing(*text, optEchoTo, false);
   else if (lowerText.StartsWith("/ping ")) SendOutMessageOrPing(*text, optEchoTo, true);
   else if (lowerText.StartsWith("/priv"))
   {
      BMessage msg(SHAREWINDOW_COMMAND_OPEN_PRIVATE_CHAT_WINDOW);
      if (text->Length() > 6) msg.AddString("users", &(text->Cstr())[6]);
      PostMessage(&msg);
   }
   else if (lowerText.StartsWith("/fontsize"))
   {
      SetFontSize(lowerText);
   }
   else if (lowerText.StartsWith("/font"))
   {
      SetFont(lowerText, true);
   }
   else if (lowerText.StartsWith("/nick "))
   {
      _userNameEntry->SetText(text->Cstr()+6);
      PostMessage(SHAREWINDOW_COMMAND_USER_CHANGED_NAME);
   }
   else if (lowerText.StartsWith("/screenshot"))
   {
      DoScreenShot(text->Substring(11).Trim(), optEchoTo);
   }
   else if (lowerText.StartsWith("/status "))
   {
      _userStatusEntry->SetText(text->Cstr()+8);
      PostMessage(SHAREWINDOW_COMMAND_USER_CHANGED_STATUS);
   }
   else if (lowerText.Equals("/clear"))
   {
      PostMessage(SHAREWINDOW_COMMAND_CLEAR_CHAT_LOG);
   }
   else if (lowerText.StartsWith("/quit"))
   {
      PostMessage(B_QUIT_REQUESTED);
   }
   else if ((lowerText.StartsWith("/start"))||(lowerText.StartsWith("/query")))
   {
      if (text->Length() > 7) _fileNameQueryEntry->SetText(text->Cstr()+7);
      BMessage setMsg(SHAREWINDOW_COMMAND_CHANGE_FILE_NAME_QUERY); // in case we have a query going
      setMsg.AddBool("activate", true);                            // in case we don't
      PostMessage(&setMsg); 
   }
   else if (lowerText.StartsWith("/stop"))
   {
      PostMessage(SHAREWINDOW_COMMAND_DISABLE_QUERY);
   }
   else if (lowerText.StartsWith("/disconnect"))
   {
      PostMessage(SHAREWINDOW_COMMAND_DISCONNECT_FROM_SERVER);
   }
   else if (lowerText.StartsWith("/color"))
   {
      SetCustomColorsEnabled(!GetCustomColorsEnabled());
      UpdateColors();
   }
   else if (lowerText.StartsWith("/connect"))
   {
      if (text->Length() > 9) _serverEntry->SetText(text->Cstr()+9);
      PostMessage(SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER);
   }
   else if (lowerText.StartsWith("/ignore"))
   {
      if (text->Length() > 8) 
      {
         _ignorePattern = text->Substring(8).Trim();
         String s(str(STR_IGNORE_PATTERN_SET_TO));
         s += _ignorePattern;
         LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
      }
      else 
      {
         _ignorePattern = "";
         LogMessage(LOG_INFORMATION_MESSAGE, str(STR_IGNORE_PATTERN_REMOVED), NULL, NULL, false, optEchoTo);
      }
   }
   else if (lowerText.StartsWith("/watch"))
   {
      if (text->Length() > 7) 
      {
         _watchPattern = text->Substring(7).Trim();
         String s(str(STR_WATCH_PATTERN_SET_TO));
         s += _watchPattern;
         LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
      }
      else 
      {
         _watchPattern = "";
         LogMessage(LOG_INFORMATION_MESSAGE, str(STR_WATCH_PATTERN_REMOVED), NULL, NULL, false, optEchoTo);
      }
   }
   else if (lowerText.StartsWith("/autopriv"))
   {
      if (text->Length() > 10) 
      {
         _autoPrivPattern = text->Substring(10).Trim();
         String s(str(STR_AUTOPRIV_PATTERN_SET_TO));
         s += _autoPrivPattern;
         LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
      }
      else 
      {
         _autoPrivPattern = "";
         LogMessage(LOG_INFORMATION_MESSAGE, str(STR_AUTOPRIV_PATTERN_REMOVED), NULL, NULL, false, optEchoTo);
      }
   }
   else if (lowerText.StartsWith("/awaymsg"))
   {
      _oneTimeAwayStatus = "";
      if (text->Length() > 9) _awayStatus = text->Substring(9).Trim();
      String s(str(STR_AWAY_MESSAGE_SET_TO));
      s += _awayStatus;
      LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
   }
   else if ((lowerText.Equals("/away"))||(lowerText.StartsWith("/away "))) 
   {
      if (text->Length() > 6) _oneTimeAwayStatus = text->Substring(6).Trim();
      MakeAway();
   }
   else if (lowerText.StartsWith("/shell "))
   {
      String command = text->Substring(7).Trim();

      String s(str(STR_EXECUTING_SHELL_COMMAND));
      s += " [";
      s += command;
      s += "]";
      LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);

      command += " &";  // let's not lock up the GUI waiting for it...
      system(command());
   }
   else if (lowerText.StartsWith("/onidle"))
   {
      _onIdleString = lowerText.Substring(7).Trim();

      String s(str(STR_IDLE_COMMAND_SET_TO)); 
      s += " [";
      s += _onIdleString();
      s += "]";
      LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.StartsWith("/onlogin "))
   {
      String ol = lowerText.Substring(9).Trim();
      _onLoginStrings.AddTail(ol);

      String report(str(STR_ADDED_STARTUP_COMMAND)); 
      report += ol;
      LogMessage(LOG_INFORMATION_MESSAGE, report(), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.Equals("/clearonlogin"))
   {
      _onLoginStrings.Clear();
      LogMessage(LOG_INFORMATION_MESSAGE, str(STR_ONLOGIN_COMMANDS_CLEARED), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.Equals("/serverinfo"))
   { 
      _showServerStatus = true;
      NetClient()->SendGetParamsMessage();  // request server status.
      LogMessage(LOG_INFORMATION_MESSAGE, str(STR_SERVER_STATUS_REQUESTED), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.Equals("/unban"))
   {
      char temp[256];
      sprintf(temp, str(STR_REMOVING_PLU_UPLOAD_BANS), _bans.GetNumItems());
      _bans.Clear();
      LogMessage(LOG_INFORMATION_MESSAGE, temp, NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.StartsWith("/unalias "))
   {
      String which = lowerText.Substring(9).Trim();
      if (_aliases.Remove(which) == B_NO_ERROR)
      {
         String s(str(STR_REMOVED_ALIAS));
         s += " ";
         s += which;
         LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
      }
   }
   else if (lowerText.StartsWith("/alias"))
   {
      String arg = text->Substring(6).Trim();
      if (arg.Length() > 0)
      {
         StringTokenizer tok(arg());
         const char * key = tok.GetNextToken();
         const char * value = tok.GetRemainderOfString();
         if (key)
         {
            if (value)
            {
               String v(value);
               v = v.Trim();
               _aliases.Put(key, v);
               String s(str(STR_SET_ALIAS));
               s += ' ';
               s += key;
               s += " = ";
               s += v;
               LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
            }
            else
            {
               String * value = _aliases.Get(key);
               if (value)
               {
                  String s("   ");
                  s += key;
                  s += " = ";
                  s += *value;
                  LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
               }
            }
         }
      }
      else
      {
         HashtableIterator<String, String> iter = _aliases.GetIterator();
         String nextKey, nextValue;
         while(iter.GetNextKey(nextKey) == B_NO_ERROR)
         {
            iter.GetNextValue(nextValue);
            String s("   ");
            s += nextKey;
            s += " = ";
            s += nextValue;
            LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
         }
      }
   }
   else if (lowerText.StartsWith("/title"))
   {
      StringTokenizer tok(text->Cstr());
      (void) tok.GetNextToken();
      const char * arg = tok.GetRemainderOfString();

      BMessage updateTitle(CHATWINDOW_COMMAND_SET_CUSTOM_TITLE);
      if (arg) updateTitle.AddString("title", arg);
      (optEchoTo ? optEchoTo : this)->PostMessage(&updateTitle);

      String s(str(STR_CUSTOM_WINDOW_TITLE_IS_NOW));
      s += ": ";
      s += arg ? arg : str(STR_DISABLED); 
      LogMessage(LOG_INFORMATION_MESSAGE, s(), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.StartsWith("/setulrate")) SetBandwidthLimit(true, lowerText, optEchoTo);
   else if (lowerText.StartsWith("/setdlrate")) SetBandwidthLimit(false, lowerText, optEchoTo);
   else if (lowerText.Equals("/help"))
   {
      LogMessage(LOG_INFORMATION_MESSAGE, str(STR_AVAILABLE_IRC_STYLE_COMMANDS), NULL, NULL, false, optEchoTo);
      LogHelp("action",     STR_TOKEN_ACTION,                  STR_DO_SOMETHING,                 optEchoTo);
      LogHelp("alias",      STR_TOKEN_NAME_AND_VALUE,          STR_CREATE_AN_ALIAS,              optEchoTo);
      LogHelp("autopriv",   STR_TOKEN_NAMES_OR_SESSION_IDS,    STR_SPECIFY_AUTOPRIV_USERS,       optEchoTo);
      LogHelp("away",       STR_TOKEN_MESSAGE_STRING,          STR_FORCE_AWAY_STATE,             optEchoTo);
      LogHelp("awaymsg",    STR_TOKEN_MESSAGE_STRING,          STR_CHANGE_THE_AUTO_AWAY_MESSAGE, optEchoTo);
      LogHelp("clear",      -1,                                STR_CLEAR_THE_CHAT_LOG,           optEchoTo);
      LogHelp("clearonlogin",  -1,                             STR_CLEAR_STARTUP_COMMANDS,       optEchoTo);
      LogHelp("color",      -1,                                STR_TOGGLE_CUSTOM_COLORS,         optEchoTo);
      LogHelp("connect",    STR_TOKEN_SERVER_NAME,             STR_CONNECT_TO_A_SERVER,          optEchoTo);
      LogHelp("disconnect", -1,                                STR_DISCONNECT_FROM_THE_SERVER,   optEchoTo);
      LogHelp("font",       STR_TOKEN_FONT,                    STR_SET_FONT,                     optEchoTo);
      LogHelp("fontsize",   STR_TOKEN_FONT_SIZE,               STR_SET_FONT_SIZE,                optEchoTo);
      LogHelp("help",       -1,                                STR_SHOW_THIS_HELP_TEXT,          optEchoTo);
      LogHelp("ignore",     STR_TOKEN_NAMES_OR_SESSION_IDS,    STR_SPECIFY_USERS_TO_IGNORE,      optEchoTo);
      LogHelp("info",       -1,                                STR_SHOW_MISCELLANEOUS_INFO,      optEchoTo);
      LogHelp("me",         STR_TOKEN_ACTION,                  STR_SYNONYM_FOR_ACTION,           optEchoTo);
      LogHelp("msg",        STR_TOKEN_NAME_OR_SESSION_ID_TEXT, STR_SEND_A_PRIVATE_MESSAGE,       optEchoTo);
      LogHelp("nick",       STR_TOKEN_NAME,                    STR_CHANGE_YOUR_USER_NAME,        optEchoTo);
      LogHelp("onidle",     STR_TOKEN_COMMAND,                 STR_SET_COMMAND_FOR_WHEN_TRANSFERS_CEASE, optEchoTo);
      LogHelp("onlogin",    STR_TOKEN_COMMAND,                 STR_ADD_STARTUP_COMMAND,          optEchoTo);
      LogHelp("priv",       STR_TOKEN_NAMES_OR_SESSION_IDS,    STR_OPEN_PRIVATE_CHAT_WINDOW,     optEchoTo);
      LogHelp("ping",       STR_TOKEN_NAMES_OR_SESSION_IDS,    STR_PING_OTHER_CLIENTS,           optEchoTo);
      LogHelp("quit",       -1,                                STR_QUIT_BESHARE,                 optEchoTo);  
      LogHelp("screenshot", -1,                                STR_SHARE_SCREENSHOT,             optEchoTo);
      LogHelp("serverinfo", -1,                                STR_REQUEST_SERVER_STATUS,        optEchoTo);
      LogHelp("setdlrate",  STR_TOKEN_BYTES_PER_SECOND,        STR_SET_MAX_DOWNLOAD_RATE,        optEchoTo);
      LogHelp("setulrate",  STR_TOKEN_BYTES_PER_SECOND,        STR_SET_MAX_UPLOAD_RATE,          optEchoTo);
      LogHelp("shell",      STR_TOKEN_SHELL_COMMAND,           STR_EXECUTE_SHELL_COMMAND,        optEchoTo);
      LogHelp("start",      STR_TOKEN_QUERY_STRING,            STR_START_A_NEW_QUERY,            optEchoTo);
      LogHelp("status",     STR_STATUS,                        STR_SET_USER_STATUS_STRING,       optEchoTo);
      LogHelp("stop",       -1,                                STR_STOP_THE_CURRENT_QUERY,       optEchoTo);
      LogHelp("title",      STR_TOKEN_NAME,                    STR_SET_CUSTOM_WINDOW_TITLE,      optEchoTo);
      LogHelp("unalias",    STR_TOKEN_NAME,                    STR_REMOVE_AN_ALIAS,              optEchoTo);
      LogHelp("unban",      -1,                                STR_REMOVE_ALL_UPLOAD_BANS,       optEchoTo);
      LogHelp("watch",      STR_TOKEN_NAMES_OR_SESSION_IDS,    STR_SPECIFY_USERS_TO_WATCH,       optEchoTo);
   }
   else if (lowerText.Equals("/info"))
   {
      LogPattern(str(STR_CURRENT_IGNORE_PATTERN_IS),   _ignorePattern,   optEchoTo);
      LogPattern(str(STR_CURRENT_WATCH_PATTERN_IS),    _watchPattern,    optEchoTo);
      LogPattern(str(STR_CURRENT_AUTOPRIV_PATTERN_IS), _autoPrivPattern, optEchoTo);
      LogRateLimit(str(STR_MAX_DOWNLOAD_RATE_IS),      _maxDownloadRate, optEchoTo);
      LogRateLimit(str(STR_MAX_UPLOAD_RATE_IS),        _maxUploadRate,   optEchoTo);

      char tbuf1[32]; GetByteSizeString(_totalBytesDownloaded, tbuf1);
      char tbuf2[32]; GetByteSizeString(_totalBytesUploaded,   tbuf2);
      char buf[128]; sprintf(buf, str(STR_TRANSFER_REPORT), tbuf1, tbuf2);
      LogMessage(LOG_INFORMATION_MESSAGE, buf, NULL, NULL, false, optEchoTo);
   }
   else if ((lowerText.StartsWith("/me") == false)&&(lowerText.StartsWith("/")&&(!lowerText.StartsWith("//"))))  // double slash means escape the starting slash
   {
      String err(str(STR_ERROR_UNKNOWN_COMMAND));
      err += " \"";
      StringTokenizer tok(text->Cstr());
      err += tok.GetNextToken();
      err += "\".  ";
      err += str(STR_TYPE_HELP_FOR_LIST_OF_AVAILABLE_COMMANDS);
      LogMessage(LOG_ERROR_MESSAGE, err(), NULL, NULL, false, optEchoTo);
   }
   else if (lowerText.Length() > 0)
   {
      const char * txt = text->Cstr()+(((lowerText.StartsWith("/me")==false)&&(lowerText[0]=='/'))?1:0);
      // Public chat is broadcast to every connected server.
      for (uint32 cc=0; cc<_connections.GetNumItems(); cc++)
         if (_connections[cc]->IsConnected()) _connections[cc]->Client()->SendChatMessage("*", txt);  // if started with double slash, remove escape
      LogMessage(LOG_LOCAL_USER_CHAT_MESSAGE, txt, NULL, NULL, false, optEchoTo);
   }
}

void ShareWindow :: SetBandwidthLimit(bool upload, const String & lowerText, ChatWindow * optEchoTo)
{
   StringTokenizer tok(lowerText());
   (void) tok();  // throw away the keyword

   const char * arg = tok();
   uint32 limit = arg ? atoi(arg) : 0;
   if (upload)
   {
      _maxUploadRate = limit;   
      LogRateLimit(str(STR_MAX_UPLOAD_RATE_IS), _maxUploadRate, optEchoTo);
   }
   else
   {
      _maxDownloadRate = limit;   
      LogRateLimit(str(STR_MAX_DOWNLOAD_RATE_IS), _maxDownloadRate, optEchoTo);
   }
}

// Returns true iff (user) matches the user filter string(filter)
// Not used in SendChatText() for security/privacy reasons (we need an _ordered_ grep there!)
bool
ShareWindow :: MatchesUserFilter(const RemoteUserItem * user, const char * filter) const
{
   StringTokenizer idTok(filter, ","); // identifiers may be separated by commas (but not spaces, as those may be parts of the users' names!)
   const char * n;
   while((n = idTok.GetNextToken()) != NULL)
   {
      String next(n);
      next = next.Trim();

      // Is this item our user's session ID?
      if (strcmp(user->GetSessionID(), next()) == 0) return true;
      else
      {
         // Does this item (interpreted as a regex) match our user's name?
         MakeRegexCaseInsensitive(next);
         StringMatcher sm(next());
         String userName = String(SubstituteLabelledURLs(user->GetDisplayHandle())).Trim();
         if ((userName.Length() > 0)&&(sm.Match(userName()))) return true;
      }
   }
   return false;
}

const char *
ShareWindow ::
GetUserNameBySessionID(ServerConnection * conn, const char * sessionID) const
{
   RemoteUserItem * user;
   return (_users.Get(MakeUserKey(conn ? conn : PrimaryConnection(), sessionID)(), user) == B_NO_ERROR) ? user->GetVerbatimHandle() : NULL;
}         

void ShareWindow :: GetUserNameForSession(const char * sessionID, String & retUserName) const
{
   const RemoteUserItem * user = FindUserBySessionID(sessionID);
   retUserName = user ? user->GetVerbatimHandle() : str(STR_UNKNOWN);
}

void ShareWindow :: GetLocalUserName(String & retLocalUserName) const
{
   String ret(NetClient()->GetLocalUserName());
   retLocalUserName = ret;
}

void ShareWindow :: GetLocalSessionID(String & retLocalSessionID) const
{
   String ret(NetClient()->GetLocalSessionID());
   retLocalSessionID = ret;
}


void
ShareWindow ::
UpdatePrivateWindowUserList(PrivateChatWindow * w, const char * target)
{
   // Resend the user list to the window, so it can update its user list
   w->PostMessage(PrivateChatWindow::PRIVATE_WINDOW_REMOVE_USER);  // clear old users
   HashtableIterator<const char *, RemoteUserItem *> iter = _users.GetIterator();
   RemoteUserItem * user;
   while(iter.GetNextValue(user) == B_NO_ERROR)  // add new matching users
   {
      if (MatchesUserFilter(user, target))
      {
         BMessage msg(PrivateChatWindow::PRIVATE_WINDOW_ADD_USER);
         msg.AddString("id", user->GetSessionID());
         msg.AddString("name", user->GetDisplayHandle());
         w->PostMessage(&msg);
      }
   }
}

void
ShareWindow ::
SetQueryInProgress(ServerConnection * conn, bool qp)
{
   (void) conn;  // phase 1: threaded through; aggregate query state handling comes later
   if (qp != (_queryInProgressRunner != NULL))
   {
      if (qp)
      {
         BMessenger toMe(this);
         _queryInProgressRunner = new BMessageRunner(toMe, new BMessage(SHAREWINDOW_COMMAND_QUERY_IN_PROGRESS_ANIM), 100000LL); //  10fps
      }
      else 
      {
         delete _queryInProgressRunner;
         _queryInProgressRunner = NULL;
         DrawQueryInProgress(false);
      }
   }
}

void
ShareWindow ::
SortResults()
{
   _resultsView->SortItems();
}

void
ShareWindow ::
DrawQueryInProgress(bool inProgress)
{
   BView * clv = _resultsView->GetColumnLabelView();

   BRect radarBounds(clv->Bounds());
   radarBounds.right = 19.0f;
   radarBounds.InsetBy(2,2);

   BPoint center((radarBounds.left+radarBounds.right)/2.0f, ((radarBounds.top+radarBounds.bottom)/2.0f)-1.0f);
   BPoint radius(center.x-radarBounds.left, center.y-radarBounds.top);

   // draw dee leetle radar screen, doop de doop de doo
   if (inProgress)
   {
      if (_lastInProgress != inProgress)
      {
         clv->SetHighColor(0,0,0);
         clv->FillEllipse(center, radius.x, radius.y, B_SOLID_HIGH);
         clv->SetHighColor(ui_color(B_PANEL_TEXT_COLOR));  // outline must contrast with the themed header
         clv->StrokeEllipse(center, radius.x, radius.y, B_SOLID_HIGH);
      }
      rgb_color color = {0, 0, 0, 255};  // BeBackgroundGrey;
      const float diff = 30.0f;
      const float total = 180.0f;
      radius.x -= 1.0f;  // don't overdraw the outline!
      radius.y -= 1.0f;
      for (float a=_radarSweep; a>_radarSweep-total; a-=diff)
      {
         clv->SetHighColor(color);
         clv->FillArc(center, radius.x, radius.y, a, diff);
         color.green = (uint8)(((float)color.green*0.7f)+(255.0f*0.3f));
      }
      _radarSweep -= diff/2.0f;
   }
   else 
   {
      clv->FillEllipse(center, radius.x, radius.y, B_SOLID_LOW);
      _radarSweep = 0.0f;
   }

   _lastInProgress = inProgress;
}


void 
ShareWindow :: UpdatePagingButtons()
{
   uint32 numPages = _resultsPages.GetNumItems();
   _prevPageButton->SetEnabled((numPages > 1)&&(_currentPage > 0));
   _nextPageButton->SetEnabled((numPages > 1)&&(_currentPage < numPages-1));
}

void
ShareWindow :: DispatchMessage(BMessage * msg, BHandler * handler)
{
   switch(msg->what)
   {
      case B_MOUSE_DOWN:
      {
              if ((handler == _resultsView)&&(_resultsView->IsFocus() == false)) _resultsView->MakeFocus();
         else if ((handler == _usersView)&&(_usersView->IsFocus() == false)) _usersView->MakeFocus();
      }
      break;

      case B_KEY_DOWN:
      {
         int8 c;
         int32 modifiers;
         if ((msg->FindInt32("modifiers", &modifiers) == B_NO_ERROR)&&
             (msg->FindInt8("byte", &c)               == B_NO_ERROR))
         {
            switch(c)
            {
               case B_ENTER: 
                  if ((IsConnected())&&(handler == _fileNameQueryEntry->TextView())) PostMessage(SHAREWINDOW_COMMAND_ENABLE_QUERY);
               break;
                
               case B_UP_ARROW: case B_DOWN_ARROW:
                  if (modifiers & B_COMMAND_KEY) 
                  {
                     _transferList->MoveSelectedItems((c == B_UP_ARROW) ? -1 : 1);
                     msg = NULL;
                  }
               break;
            }
         }
      }
      break;
   }
   if (msg) ChatWindow::DispatchMessage(msg, handler);
}

void
ShareWindow :: UserChatted()
{
   // Watch for selected UI events to see when the user is back
   _lastInteractionAt = system_time();
   for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->ResetAutoReconnectAttemptCount();  // if user is here, don't make him wait for a reconnect
   if (_idle)
   {
      _idle = false;
      PostMessage(SHAREWINDOW_COMMAND_UNIDLE);
   }
}


void
ShareWindow :: LogStat(int statName, const char * statValue)
{
   String temp(str(statName));
   temp += ":    ";
   temp += statValue;
   LogMessage(LOG_INFORMATION_MESSAGE, temp());
}
   

String
ShareWindow :: MakeTimeElapsedString(int64 t) const
{
   int64 seconds = t / 1000000;
   int64 minutes = seconds / 60;  seconds = seconds % 60;
   int64 hours   = minutes / 60;  minutes = minutes % 60;
   int64 days    = hours   / 24;  hours   = hours   % 24;
   int64 weeks   = days    /  7;  days    = days    % 7;

   char temp[256];
   String s;

   if (weeks > 0)
   {
      sprintf(temp, "%Li %s, ", (long long int) weeks, str(STR_WEEKS));
      s += temp;
   }

   if ((weeks > 0)||(days > 0))
   {
      sprintf(temp, "%Li %s, ", (long long int) days, str(STR_DAYS));
      s += temp;
   }

   sprintf(temp, "%Li:%02Li:%02Li", (long long int) hours, (long long int) minutes, (long long int) seconds);
   s += temp;

   return s;
}

void
ShareWindow :: ServerParametersReceived(const Message & params)
{
   if (_showServerStatus)
   {
      _showServerStatus = false;
      LogMessage(LOG_INFORMATION_MESSAGE, str(STR_SERVER_STATUS));

      const char * serverVersion;
      if (params.FindString(PR_NAME_SERVER_VERSION, &serverVersion) == B_NO_ERROR) LogStat(STR_SERVER_VERSION, serverVersion);

      int64 serverUptime;
      if (params.FindInt64(PR_NAME_SERVER_UPTIME, &serverUptime) == B_NO_ERROR) LogStat(STR_SERVER_UPTIME, MakeTimeElapsedString(serverUptime)());

      const char * sessionRoot;
      if (params.FindString(PR_NAME_SESSION_ROOT, &sessionRoot) == B_NO_ERROR) LogStat(STR_LOCAL_SESSION_ROOT, sessionRoot);

      int64 memAvailable, memUsed;
      if ((params.FindInt64(PR_NAME_SERVER_MEM_AVAILABLE, &memAvailable) == B_NO_ERROR)&&
          (params.FindInt64(PR_NAME_SERVER_MEM_USED,      &memUsed)      == B_NO_ERROR))
      {
         const float oneMeg = 1024.0f * 1024.0f;
         float memAvailableMB = ((float)memAvailable)/oneMeg;
         float memUsedMB      = ((float)memUsed)     /oneMeg;
         char temp[256];
         sprintf(temp, str(STR_MEMORY_USED_AVAILABLE), memUsedMB, memAvailableMB);
         LogStat(STR_SERVER_MEMORY_USAGE, temp);
      }
   }
   UpdateTitleBar();
}

bool ShareWindow :: AreMessagesEqual(const BMessage & m1, const BMessage & m2) const
{
   if (m1.what != m2.what) return false;
   if (m1.CountNames(B_ANY_TYPE) != m2.CountNames(B_ANY_TYPE)) return false;
   if (IsFieldSuperset(m1, m2) == false) return false;
   if (IsFieldSuperset(m2, m1) == false) return false;
   return true;
}

bool ShareWindow :: IsFieldSuperset(const BMessage & m1, const BMessage & m2) const
{
#if B_BEOS_VERSION_DANO
   const char * name;
#else
   char * name;
#endif
   type_code type1;
   int32 count1;
   for (int32 i=0; (m1.GetInfo(B_ANY_TYPE, i, &name, &type1, &count1) == B_NO_ERROR); i++)
   {
      type_code type2;
      int32 count2;
      if ((m2.GetInfo(name, &type2, &count2) != B_NO_ERROR)||(type2 != type1)||(count2 != count1)) return false;

      for (int32 j=0; j<count1; j++)
      {
         if (type1 == B_MESSAGE_TYPE)
         {
            BMessage s1, s2;
            if ((m1.FindMessage(name, j, &s1) != B_NO_ERROR)||
                (m2.FindMessage(name, j, &s2) != B_NO_ERROR)||
                (AreMessagesEqual(s1, s2) == false)) return false;
         }
         else
         {
            const void * data1;
            const void * data2;
            ssize_t size1;
            ssize_t size2;
            if ((m1.FindData(name, type1, j, &data1, &size1) != B_NO_ERROR)||
                (m2.FindData(name, type1, j, &data2, &size2) != B_NO_ERROR)||
                (size1 != size2) ||
                (memcmp(data1, data2, size1) != 0)) return false;
         }
      }
   }
   return true;
}                  

void
ShareWindow :: BeginAutoReconnect(ServerConnection * conn)
{
   if (conn == NULL) return;

   if (conn->IncrementAutoReconnectAttemptCount() > 0)
   {
      // for subsequent tries, we wait a while longer each time
      ResetAutoReconnectState(conn, false);  // make sure no runner is currently going
      uint32 reconnectDelayMinutes = conn->GetAutoReconnectAttemptCount()-1;
      char buf[128];
      sprintf(buf, str(STR_WILL_ATTEMPT_AUTO_RECONNECT_IN_PLU_MINUTES), reconnectDelayMinutes);
      LogMessage(LOG_INFORMATION_MESSAGE, buf);
      BMessage runnerMsg(SHAREWINDOW_COMMAND_AUTO_RECONNECT);
      runnerMsg.AddInt32("connid", conn->GetConnID());
      conn->SetAutoReconnectRunner(new BMessageRunner(BMessenger(this), &runnerMsg, reconnectDelayMinutes*60*1000000LL));
      UpdateConnectStatus(false);  // so that the disconnect button will become enabled
   }
   else DoAutoReconnect(conn);
}

void
ShareWindow :: DoAutoReconnect(ServerConnection * conn)
{
   ResetAutoReconnectState(conn, false);  // once the connection is started, the runner is unnecessary
   LogMessage(LOG_INFORMATION_MESSAGE, str(STR_ATTEMPTING_AUTO_RECONNECT));
   ReconnectToServer(conn);  // reconnect immediately
}

void ShareWindow :: ReconnectToServer(ServerConnection * conn)
{
   if (conn == NULL) return;

   // The primary connection follows the server entry field; extra connections
   // reconnect to their own stored server name.
   if (conn == PrimaryConnection()) conn->SetServerName(_serverEntry->Text());

   // Don't open a second session to a box we're already on (e.g. the same server named
   // once by hostname and once by IP): it shows us multiple times and can get us dropped.
   // The connection stays configured but idle; the user can remove it if unwanted.
   ServerConnection * dup = FindOnlineConnectionWithSameIP(conn);
   if (dup)
   {
      char buf[192];
      snprintf(buf, sizeof(buf), str(STR_SKIP_DUPLICATE_SERVER), conn->GetServerName()(), dup->GetServerName()());
      LogMessage(LOG_INFORMATION_MESSAGE, buf);
      UpdateConnectStatus(false);
      return;
   }

   const String serverStr = conn->GetServerName();
   const char * server = serverStr();
   if (server)
   {
      StringTokenizer tok(server, " :");
      const char * host = tok.GetNextToken();
      if (host)
      {
         const char * portStr = tok.GetNextToken();
         int port = portStr ? atoi(portStr) : 0;
         if (port <= 0) port = 2960;
         conn->Client()->ConnectToServer(host, (uint16) (port ? port : 2960));
      }
   }
   UpdateConnectStatus(true);
}

void
ShareWindow ::
ResetAutoReconnectState(ServerConnection * conn, bool resetCountToo)
{
   if (conn == NULL) return;
   conn->SetAutoReconnectRunner(NULL);
   if (resetCountToo) conn->ResetAutoReconnectAttemptCount();
}

bool
ShareWindow ::
IsConnected() const
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++) if (_connections[i]->IsConnected()) return true;
   return false;
}

bool
ShareWindow ::
IsConnecting() const
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++) if (_connections[i]->IsConnecting()) return true;
   return false;
}

bool
ShareWindow ::
AnyAutoReconnectPending() const
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++) if (_connections[i]->GetAutoReconnectRunner()) return true;
   return false;
}

ServerConnection *
ShareWindow ::
FindConnectionByID(int32 connID) const
{
   for (uint32 i=0; i<_connections.GetNumItems(); i++) if (_connections[i]->GetConnID() == connID) return _connections[i];
   return NULL;
}

ServerConnection *
ShareWindow ::
FindConnectionByServerName(const char * serverName) const
{
   if ((serverName == NULL)||(serverName[0] == '\0')) return NULL;
   for (uint32 i=0; i<_connections.GetNumItems(); i++) if (strcasecmp(_connections[i]->GetServerName()(), serverName) == 0) return _connections[i];
   return NULL;
}

ServerConnection *
ShareWindow ::
FindOnlineConnectionWithSameIP(ServerConnection * conn) const
{
   if ((conn == NULL)||(_connections.GetNumItems() < 2)) return NULL;
   const uint32 ip = ResolveServerIPv4(conn->GetServerName()());
   if (ip == 0) return NULL;   // can't resolve -> can't compare; let it try to connect
   for (uint32 i=0; i<_connections.GetNumItems(); i++)
   {
      ServerConnection * c = _connections[i];
      if (c == conn) continue;
      if (((c->IsConnected())||(c->IsConnecting()))&&(ResolveServerIPv4(c->GetServerName()()) == ip)) return c;
   }
   return NULL;
}

String
ShareWindow ::
GetConnectedTo() const
{
   return PrimaryConnection() ? PrimaryConnection()->GetServerName() : String("");
}

void 
ShareWindow :: 
PauseAllUploads()
{
   for (int32 i=_transferList->CountItems()-1; i>=0; i--)
   {
      ShareFileTransfer * xfr = (ShareFileTransfer *) _transferList->ItemAt(i);
      if (xfr->IsUploadSession())
      {
         if (xfr->IsWaitingOnLocal() == false) xfr->RequeueTransfer();
         xfr->SetBeginTransferEnabled(false);
      }
   }
   _transferList->Invalidate();
   DequeueTransferSessions();
}

void 
ShareWindow :: 
ResumeAllUploads()
{
   uint32 num = _transferList->CountItems();
   for (uint32 i=0; i<num; i++)
   {
      ShareFileTransfer * xfr = (ShareFileTransfer *) _transferList->ItemAt(i);
      if ((xfr->IsUploadSession())&&(xfr->IsWaitingOnLocal()))
      {
         if (xfr->GetBeginTransferEnabled()) xfr->BeginTransfer();
                                        else xfr->SetBeginTransferEnabled(true);
      }
   }
   _transferList->Invalidate();
   DequeueTransferSessions();
}

void 
ShareWindow :: SetLocalUserName(const char * name)
{
   // Never let an empty name reach the network: a blank name publishes an empty
   // "beshare/name" node, so every other client shows us as a nameless row.
   // Fall back to the factory default instead (classic BeShare behaviour).
   if ((name == NULL)||(String(name).Trim().Length() == 0)) name = FACTORY_DEFAULT_USER_NAME;

   _userNameEntry->SetText(name);
         
   // See if the new name is in our user name list;  if not, add it to the beginning
   UpdateLRUMenu(_userNameMenu, name, SHAREWINDOW_COMMAND_USER_SELECTED_USER_NAME, "username", 20, true);

   // Apply the name to EVERY connection, not just the primary: each connection
   // publishes its own "beshare/name" node, so a secondary server would otherwise
   // show us under its client's default name (e.g. "binky") instead of ours.
   for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetLocalUserName(name);
   String s(str(STR_YOUR_NAME_HAS_BEEN_CHANGED_TO));
   s += NetClient()->GetLocalUserName();
   LogMessage(LOG_USER_EVENT_MESSAGE, s());

   // Keep the Settings window's Profile field in sync (e.g. name changed via /nick).
   if (_settingsMessenger.IsValid())
   {
      BMessage up(ShareSettingsWindow::MSG_PROFILE_UPDATE);
      up.AddString("username", name);
      (void) _settingsMessenger.SendMessage(&up);
   }

   _resultsView->MakeFocus();  // so that when the user presses a key, it drops to the _textEntry
}

void 
ShareWindow :: SetLocalUserStatus(const char * status)
{
   _userStatusEntry->SetText(status);

   // See if the new status is in our user status list;  if not, add it to the beginning
   UpdateLRUMenu(_userStatusMenu, status, SHAREWINDOW_COMMAND_USER_SELECTED_USER_STATUS, "userstatus", 20, true);

   // Same as the name: every connection publishes its own status node, so apply
   // the status to all of them (otherwise secondary servers keep the default).
   for (uint32 i=0; i<_connections.GetNumItems(); i++) _connections[i]->Client()->SetLocalUserStatus(status);
   String s(str(STR_YOUR_STATUS_HAS_BEEN_CHANGED_TO));
   s += NetClient()->GetLocalUserStatus();
   LogMessage(LOG_USER_EVENT_MESSAGE, s());

   _SetHeaderStatusLabel(status);   // reflect it on the header's quick-status menu

   // Keep the Settings window's Profile field in sync (e.g. auto-away).
   if (_settingsMessenger.IsValid())
   {
      BMessage up(ShareSettingsWindow::MSG_PROFILE_UPDATE);
      up.AddString("userstatus", status);
      (void) _settingsMessenger.SendMessage(&up);
   }

   _resultsView->MakeFocus();  // so that when the user presses a key, it drops to the _textEntry
}

void
ShareWindow :: _SetHeaderStatusLabel(const char * status)
{
   if (_headerBanner) _headerBanner->SetStatus((status && status[0]) ? status : FACTORY_DEFAULT_USER_STATUS);
}

void ShareWindow :: SetServer(const char * server)
{
   bool reconnect = ((IsConnected() == false)||(strcasecmp(server, _serverEntry->Text())));
   _serverEntry->SetText(server);
   if (reconnect) PostMessage(SHAREWINDOW_COMMAND_RECONNECT_TO_SERVER);
}

void ShareWindow :: SetQuery(const char * query)
{
   _fileNameQueryEntry->SetText(query);
   SetQueryEnabled(false);  // force query resend
   if (strlen(query) > 0) SetQueryEnabled(true);
}

void ShareWindow :: SendMessageToServer(const MessageRef & msg)
{
   NetClient()->SendMessageToSessions(msg, true);
}

BBitmap * ShareWindow :: GetDoubleBufferBitmap(uint32 width, uint32 height)
{
   // First make sure our background bitmap is large enough for this request...
   if ((_doubleBufferBitmap == NULL)||(_doubleBufferBitmap->Bounds().Width() < width)||(_doubleBufferBitmap->Bounds().Height() < height)||(_doubleBufferBitmap->ColorSpace() != BScreen(this).ColorSpace()))
   {
      width  *= 2;  // leave room to grow too
      height *= 2;

      if (_doubleBufferBitmap)
      {
         _doubleBufferBitmap->RemoveChild(_doubleBufferView);
         delete _doubleBufferBitmap;
      }
      _doubleBufferBitmap = new BBitmap(BRect(0,0,width,height), BScreen(this).ColorSpace(), true);
      _doubleBufferView->ResizeTo(width, height);
      _doubleBufferBitmap->AddChild(_doubleBufferView);
   }
   return _doubleBufferBitmap;
}

status_t ShareWindow :: ShareScreenshot(const String & fileName)
{
   status_t ret = B_ERROR;
   BTranslatorRoster * roster = BTranslatorRoster::Default();
   if (roster)
   {
      BBitmap * screenshot = NULL;
      if (BScreen().GetBitmap(&screenshot) == B_NO_ERROR)
      {
         if (screenshot->LockBits() == B_NO_ERROR)
         {
            BFile file(&_shareDir, fileName(), B_WRITE_ONLY|B_CREATE_FILE|B_ERASE_FILE);
            if (file.InitCheck() == B_NO_ERROR)
            {
               BBitmap * convertedBitmap = NULL;
               color_space cs = screenshot->ColorSpace();
               if ((cs!=B_CMAP8)&&(cs!=B_RGB32))
               {
                  // For some reason, the PNG translator can't handle bit depths other than 8 or 32;
                  // So we'll convert other bit depths into 32-bit depth format first.
                  convertedBitmap = new BBitmap(screenshot->Bounds(), B_RGB32, true);
                  if (convertedBitmap->Lock())
                  {
                     BView * drawView = new BView(screenshot->Bounds(), NULL, B_FOLLOW_NONE, B_WILL_DRAW);
                     convertedBitmap->AddChild(drawView);
                     drawView->DrawBitmap(screenshot);
                     drawView->Sync();
                     convertedBitmap->Unlock();
                  }

                  if (convertedBitmap->LockBits() != B_NO_ERROR)
                  {
                     delete convertedBitmap;
                     convertedBitmap = NULL;
                  }
               }

               BBitmapStream stream(convertedBitmap ? convertedBitmap : screenshot);
               if (roster->Translate(&stream, NULL, NULL, &file, B_PNG_FORMAT) == B_NO_ERROR) 
               {
                  const char * mimeString = "image/png";
                  (void) file.WriteAttr("BEOS:TYPE", B_MIME_TYPE, 0, mimeString, strlen(mimeString)+1);
                  ret = B_NO_ERROR;
               }
               (void) stream.DetachBitmap(convertedBitmap ? &convertedBitmap : &screenshot);
               if (convertedBitmap)
               {
                  convertedBitmap->UnlockBits();
                  delete convertedBitmap;
               }
            }
            screenshot->UnlockBits();
         }
         delete screenshot;
      }
   }
   return ret;
}

void ShareWindow :: DoScreenShot(const String & fn, ChatWindow * optEchoTo)
{
   String fileName = fn;

   if (fileName.Length() > 0)
   {
      if (fileName.EndsWith(".png") == false) fileName += ".png";
   }
   else 
   {
      // Generate a nice filename based on our name and the time
      fileName = "beshare_screenshot-";
      fileName += NetClient()->GetLocalUserName();
      fileName += '-';
      time_t now = time(NULL);
      char timeBuf[128];
      ctime_r(&now, timeBuf);
      fileName += timeBuf;
      fileName.Replace(' ', '_');  // awkward
      fileName.Replace('@', '_');  // illegal
      fileName.Replace('/', '_');  // illegal
      fileName = fileName.Trim()+".png";
   }

   if (ShareScreenshot(fileName) == B_NO_ERROR)
   {
      String ad("/me ");
      ad += str(STR_IS_NOW_SHARING_A_SCREENSHOT);
      ad += ": beshare:";

      String fn = fileName;
      EscapeRegexTokens(fn);
      fn.Replace(' ', '?');
      fn.Replace('@', '?');
      fn.Replace('/', '?');

      ad += fn;
      String sid = NetClient()->GetLocalSessionID();
      if ((IsConnected())&&(sid.Length() > 0)) 
      {
         ad += "@";
         ad += sid;
      }
      if (optEchoTo)
      {
         BMessage textMsg(CHATWINDOW_COMMAND_SEND_CHAT_TEXT);
         textMsg.AddString("text", ad());
         optEchoTo->PostMessage(&textMsg);
      }
      else SendChatText(ad, optEchoTo);
   }
   else LogMessage(LOG_ERROR_MESSAGE, str(STR_ERROR_SHARING_SCREENSHOT), NULL, NULL, false, optEchoTo);
}

void ShareWindow :: SetSplit(int which, int pos, bool isPercent, char dir)
{
   SplitPane * sp = NULL;
   switch(which)
   {
      case 0:  sp = _mainSplit;            break;
      case 1:  sp = _resultsTransferSplit; break;
      case 2:  sp = _chatUsersSplit;       break;
   }
   if (sp)
   {
      uint a = sp->GetAlignment();
      switch(dir)
      {
         case 'v': case 'V':  a = B_VERTICAL;   break;
         case 'h': case 'H':  a = B_HORIZONTAL; break;
      }
      sp->SetAlignment(a);

      float extent = (a == B_VERTICAL) ? sp->Bounds().Width() : sp->Bounds().Height();
      float newPos = (isPercent) ? extent*muscleClamp(((float)pos),0.0f,100.0f)/100.0f : muscleClamp((float)pos, 0.0f, extent);
      newPos = muscleClamp(newPos, (a == B_VERTICAL) ? sp->GetMinSizeOne().x : sp->GetMinSizeOne().y, (a == B_VERTICAL) ? sp->Bounds().Width()-sp->GetMinSizeTwo().x : sp->Bounds().Height()-sp->GetMinSizeTwo().y);
      BPoint oldPos = sp->GetBarPosition();
      sp->SetBarPosition(BPoint((a==B_VERTICAL)?newPos:oldPos.x, (a==B_VERTICAL)?oldPos.y:newPos));
   }
}

void ShareWindow :: FrameResized(float w, float h)
{
   ChatWindow::FrameResized(w, h);

   // Show or hide some of the less-necessary top-view controls so that things
   // don't look too messy when the window has been made skinny

   // The Server field now lives on the query row, so it hides/shows together with
   // the whole query view when the window gets too narrow.
   bool queryShouldBeHidden = (_fileNameQueryEntry->Bounds().Width() < 5.0f);
   if (queryShouldBeHidden != _queryView->IsHidden())
   {
      if (queryShouldBeHidden) _queryView->Hide();
                          else _queryView->Show();
   }
}

};  // end namespace beshare
