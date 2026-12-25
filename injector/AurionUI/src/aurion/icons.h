// Vector icon set drawn with Direct2D geometry (24x24 viewbox).
#pragma once
#include "gfx.h"

enum class Icon {
    FilePen, Compass, Download, User, Gear, History,
    LayoutGrid, PanelLeft, PanelRight, PanelBottom,
    Plus, Search, ChevronRight, ChevronDown, Book, Script, Folder, Play, Trash, Save, Copy, Sparkles, Roblox,
    Home, Shield, Palette, File, Clock, Discord, FolderOpen, Sliders, Plug, CodeCircle, Roller, Server, Keyboard, Globe, Key,
    Refresh, Star, Check, Warning, Eye, Heart, X, Archive, Square, CheckSquare, RadioOn, RadioOff, UserCircle, Bolt, Stop, Info,
    ArrowRight, Minus, Maximize, Restore, Syringe
};

void DrawIcon(Gfx& g, Icon icon, const RectF& box, Color color, float stroke = 1.6f);
void DrawLogo(Gfx& g, const RectF& box, Color color);
