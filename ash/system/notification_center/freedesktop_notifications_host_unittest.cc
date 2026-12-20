#include "ash/system/notification_center/freedesktop_notifications_host.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace ash {
namespace {

TEST(FreedesktopNotificationsMarkupTest, StripsTagsAndDecodesEntities) {
  EXPECT_EQ(u"Ready & running",
            SanitizeNotificationMarkup("<b>Ready</b> &amp; running"));
  EXPECT_EQ(u"italic link", SanitizeNotificationMarkup(
                                "<i>italic</i> <a href=\"https://example.com\">"
                                "link</a>"));
  EXPECT_EQ(u"<value>", SanitizeNotificationMarkup("&lt;value&gt;"));
  EXPECT_EQ(u"\"quoted\" 'single'",
            SanitizeNotificationMarkup("&quot;quoted&quot; &#39;single&#39;"));
}

TEST(FreedesktopNotificationsMarkupTest, KeepsMalformedMarkupAsText) {
  EXPECT_EQ(u"2 < 3", SanitizeNotificationMarkup("2 < 3"));
  EXPECT_EQ(u"1 < 2 && 4 > 3",
            SanitizeNotificationMarkup("1 < 2 && 4 > 3"));
  EXPECT_EQ(u"plain", SanitizeNotificationMarkup("plain"));
}

}
}
