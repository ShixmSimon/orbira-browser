// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "base/no_destructor.h"
#include "third_party/blink/renderer/core/layout/layout_theme_default.h"

namespace blink {
namespace {

class LayoutThemeOhos : public LayoutThemeDefault {
 public:
  static scoped_refptr<LayoutTheme> Create() {
    return base::AdoptRef(new LayoutThemeOhos());
  }
};

}  // namespace

LayoutTheme& LayoutTheme::NativeTheme() {
  static const base::NoDestructor<scoped_refptr<LayoutTheme>> layout_theme(
      LayoutThemeOhos::Create());
  return **layout_theme;
}

}  // namespace blink
