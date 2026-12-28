#import <Cocoa/Cocoa.h>
#import <IOKit/IOKitLib.h>
#import <CommonCrypto/CommonHMAC.h>
#import <CommonCrypto/CommonCryptor.h>
#import <CommonCrypto/CommonKeyDerivation.h>
#import <Security/Security.h>
#import <ServiceManagement/ServiceManagement.h>
#include <unistd.h>
#include <algorithm>
#include "../src/shared/Ath10kControl.hpp"
#include "../src/shared/Ath10kSupplicant.hpp"
#include "Ath10kAppWire.hpp"
#include "Ath10kTrafficRate.hpp"
#include "Ath10kPassword.h"
#import "Ath10kSSID.h"
static const CGFloat kMenuPanelWidth = 300.0;
static const CGFloat kSettingPanelWidth = 450.0;
static const CGFloat kPadding = 14.0;
static const CGFloat kWindowTopInset = 8.0;
static const CGFloat kTextFontSize = 12.0;
static const CGFloat kTextLineHeightScale = 1.4;
// Automatic adapter-restart generations before the app stops and asks for a manual retry.
// Each restart tears down and reallocates driver DMA buffers; unbounded churn fragments
// the 32-bit IOMMU arena until CE rings can no longer be mapped contiguously.
static const NSUInteger kAutoRecoveryGenerationsMax = 3;
// UI strings resolve from en.lproj/zh-Hans.lproj using the system language.
static NSString* L(NSString* key) {
	return NSLocalizedString(key, nil);
}
static NSString* ErrorText(const char* error) {
	if (!error || !*error)
		return nil;
	NSString* key = [NSString stringWithUTF8String:error];
	return key.length ? L(key) : nil;
}
// Errors the driver reports when the AP or its management exchange fails: a
// deauth/disassociation sent by the AP, an explicit auth/assoc rejection, or
// unanswered management/probe attempts. None of these implicate the password.
static BOOL IsAPKickError(const char* error) {
	static const char* known[] = {"ap-disconnected", "authentication-rejected", "association-rejected", "peer-unmapped", "vdev-start-rejected", "management-tx-failed", "management-response-timeout", "ap-probe-timeout", nullptr};
	if (!error || !*error)
		return NO;
	for (unsigned i = 0; known[i]; ++i)
		if (!strcmp(error, known[i]))
			return YES;
	return NO;
}
// Only an explicit supplicant diagnosis that the initial M2 MIC is invalid
// is strong enough to ask the user to replace a saved credential. A timeout,
// AP rejection, transport failure, or later MIC/rekey error is not proof that
// the PSK is wrong and must not trigger a misleading password prompt.
static BOOL IsCredentialFailureMessage(NSString* message) {
	if (!message.length)
		return NO;
	// Reason 15 is the driver's explicit four-way-handshake rejection
	// fingerprint. Other deauth reasons and generic handshake timeouts are
	// deliberately not treated as evidence of a bad PSK.
	return [message isEqualToString:L(@"handshake-rejected")] ||
		[message isEqualToString:L(@"Invalid MIC: check the network password.")];
}
static NSString* const kShowTrafficRate = @"Ath10kShowTrafficRate";
static BOOL ReadRegistryBoolean(io_service_t service, CFStringRef key, BOOL* value) {
	CFTypeRef raw = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
	if (!raw)
		return NO;
	BOOL ok = NO, result = NO;
	if (CFGetTypeID(raw) == CFBooleanGetTypeID()) {
		result = CFBooleanGetValue((CFBooleanRef)raw);
		ok = YES;
	} else if (CFGetTypeID(raw) == CFNumberGetTypeID()) {
		int32_t number = 0;
		ok = CFNumberGetValue((CFNumberRef)raw, kCFNumberSInt32Type, &number);
		result = number != 0;
	}
	CFRelease(raw);
	if (ok && value)
		*value = result;
	return ok;
}
static BOOL ReadTrafficCounter(io_service_t service, CFStringRef key, uint64_t* value) {
	CFTypeRef raw = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
	if (!raw)
		return NO;
	int64_t number = 0;
	BOOL ok = CFGetTypeID(raw) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)raw, kCFNumberSInt64Type, &number) && number >= 0;
	CFRelease(raw);
	if (ok)
		*value = (uint64_t)number;
	return ok;
}
static NSString* DownloadRateText(double bytes) {
	if (bytes < 10000.0) {
		return [NSString stringWithFormat:@"%.1fK/s", bytes / 1000.0];
	}
	if (bytes < 1000000.0) {
		return [NSString stringWithFormat:@"%.0fK/s", bytes / 1000.0];
	}
	return [NSString stringWithFormat:@"%.1fM/s", bytes / 1000000.0];
}

// The native status button retains its menu, hit testing and template tint.
static NSImage* TrafficStatusImage(NSImage* wifi, NSString* down) {
	NSFont* font = [NSFont monospacedDigitSystemFontOfSize:kTextFontSize weight:NSFontWeightRegular];
	NSDictionary* attrs = @{NSFontAttributeName : font, NSForegroundColorAttributeName : NSColor.blackColor};
	NSString* text = down ?: DownloadRateText(0.0);
	CGFloat textWidth = std::ceil(std::max([@"8.8M/s" sizeWithAttributes:attrs].width, [text sizeWithAttributes:attrs].width));
	CGFloat iconWidth = (wifi && wifi.size.width > 0) ? wifi.size.width : 14.0;
	CGFloat iconHeight = (wifi && wifi.size.height > 0) ? wifi.size.height : 14.0;
	const CGFloat gap = 4, height = 20;
	CGFloat textHeight = [text sizeWithAttributes:attrs].height;
	CGFloat textY = (height - textHeight) / 2.0;
	BOOL (^drawBlock)(NSRect) = ^BOOL(NSRect rect) {
	  (void)rect;
	  if (wifi && wifi.size.width > 0 && wifi.size.height > 0) {
		  [wifi drawInRect:NSMakeRect(0, (height - iconHeight) / 2.0, iconWidth, iconHeight)];
	  }
	  [text drawAtPoint:NSMakePoint(iconWidth + gap, textY) withAttributes:attrs];
	  return YES;
	};
	NSImage* image = [NSImage imageWithSize:NSMakeSize(iconWidth + gap + textWidth, height) flipped:NO drawingHandler:drawBlock];
	[image setTemplate:YES];
	return image;
}

// Keep menu panels bounded.
static NSString* TruncateMenuTextToWidth(NSString* text, CGFloat maxWidth) {
	if (!text.length)
		return text;
	NSFont* font = [NSFont menuFontOfSize:0] ?: [NSFont systemFontOfSize:NSFont.systemFontSize];
	NSDictionary* attributes = @{NSFontAttributeName : font};
	if ([text sizeWithAttributes:attributes].width <= maxWidth)
		return text;
	NSString* ellipsis = @"…";
	CGFloat ellipsisWidth = [ellipsis sizeWithAttributes:attributes].width;
	NSMutableString* result = [NSMutableString string];
	NSUInteger index = 0;
	while (index < text.length) {
		NSRange range = [text rangeOfComposedCharacterSequenceAtIndex:index];
		NSString* candidate = [text substringToIndex:NSMaxRange(range)];
		if ([candidate sizeWithAttributes:attributes].width + ellipsisWidth > maxWidth)
			break;
		[result appendString:[text substringWithRange:range]];
		index = NSMaxRange(range);
	}
	return [result stringByAppendingString:ellipsis];
}
static NSString* TruncateMenuText(NSString* text) {
	return TruncateMenuTextToWidth(text, 230.0);
}
@interface LineHeightTextField : NSTextField {
	BOOL _applyingNormalizedLineHeight;
}
@property(nonatomic, assign) CGFloat normalizedLineHeight;
@end
@implementation LineHeightTextField
- (void)applyNormalizedLineHeight {
	if (self.normalizedLineHeight <= 0.0 || _applyingNormalizedLineHeight)
		return;
	NSMutableAttributedString* text = [self.attributedStringValue mutableCopy];
	if (!text.length)
		return;
	NSMutableParagraphStyle* paragraph = [NSMutableParagraphStyle new];
	paragraph.minimumLineHeight = self.normalizedLineHeight;
	paragraph.maximumLineHeight = self.normalizedLineHeight;
	paragraph.lineSpacing = 0.0;
	[text addAttribute:NSParagraphStyleAttributeName value:paragraph range:NSMakeRange(0, text.length)];
	_applyingNormalizedLineHeight = YES;
	[super setAttributedStringValue:text];
	_applyingNormalizedLineHeight = NO;
}
- (void)setStringValue:(NSString*)aString {
	[super setStringValue:aString];
	[self applyNormalizedLineHeight];
}
- (void)setAttributedStringValue:(NSAttributedString*)value {
	[super setAttributedStringValue:value];
	[self applyNormalizedLineHeight];
}
- (void)setNormalizedLineHeight:(CGFloat)normalizedLineHeight {
	if (_normalizedLineHeight == normalizedLineHeight)
		return;
	_normalizedLineHeight = normalizedLineHeight;
	[self applyNormalizedLineHeight];
}
@end
static CGFloat NormalizedTextLineHeight(NSFont* font) {
	return ceil(font.pointSize * kTextLineHeightScale);
}
static CGFloat TextHeight(NSString* text, NSFont* font, CGFloat width) {
	if (!text.length)
		return 0;
	LineHeightTextField* label = [LineHeightTextField wrappingLabelWithString:text];
	label.font = font;
	label.maximumNumberOfLines = 0;
	label.preferredMaxLayoutWidth = width;
	label.normalizedLineHeight = NormalizedTextLineHeight(font);
	return ceil([label sizeThatFits:NSMakeSize(width, CGFLOAT_MAX)].height);
}
struct MacCrypto {
	static bool random(uint8_t* p, size_t n) { return SecRandomCopyBytes(kSecRandomDefault, n, p) == errSecSuccess; }
	static bool hmac(const uint8_t* k, size_t kl, const uint8_t* p, size_t n, uint8_t* out) {
		CCHmac(kCCHmacAlgSHA1, k, kl, p, n, out);
		return true;
	}
	static bool decrypt(const uint8_t* key, const uint8_t* in, uint8_t* out) {
		size_t done = 0;
		return CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionECBMode, key, 16, nullptr, in, 16, out, 16, &done) == kCCSuccess && done == 16;
	}
};
static uint32_t readLE32(const uint8_t* p) {
	return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
// Map RSSI (-dBm) to the variable-value levels used by the system Wi-Fi symbol.
static double SignalStrengthValue(int32_t dbm) {
	if (dbm == INT32_MIN || dbm >= -60)
		return 1.0;
	if (dbm >= -75)
		return 0.5;
	return 0.2;
}
static NSImage* WiFiStateImage(NSString* symbol, double value, CGFloat pointSize) {
	NSImage* image = nil;
	if (@available(macOS 13.0, *))
		image = [NSImage imageWithSystemSymbolName:symbol variableValue:value accessibilityDescription:nil];
	if (!image)
		image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
	if (!image && ![symbol isEqualToString:@"wifi"])
		image = [NSImage imageWithSystemSymbolName:@"wifi" accessibilityDescription:nil];
	if (!image)
		return nil;
	NSImageSymbolConfiguration* configuration = [NSImageSymbolConfiguration configurationWithPointSize:pointSize weight:NSFontWeightRegular scale:NSImageSymbolScaleMedium];
	if (configuration) {
		NSImage* sized = [image imageWithSymbolConfiguration:configuration];
		if (sized)
			image = sized;
	}
	[image setTemplate:YES];
	return image;
}
static NSImage* WhiteSymbolImage(NSImage* image) {
	if (!image)
		return nil;
	NSImage* white = [[NSImage alloc] initWithSize:image.size];
	[white lockFocus];
	[image drawInRect:NSMakeRect(0, 0, image.size.width, image.size.height)];
	[[NSColor whiteColor] setFill];
	NSRectFillUsingOperation(NSMakeRect(0, 0, image.size.width, image.size.height), NSCompositingOperationSourceIn);
	[white unlockFocus];
	[white setTemplate:NO];
	return white;
}
static NSImage* SavedWiFiIcon(double signal, BOOL connected) {
	NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(24, 24)];
	[image lockFocus];
	if (connected)
		[[NSColor colorWithSRGBRed:0.18 green:0.55 blue:1.0 alpha:1.0] setFill];
	else
		[[NSColor.labelColor colorWithAlphaComponent:0.10] setFill];
	[[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(0, 0, 24, 24)] fill];
	NSImage* glyph = WiFiStateImage(@"wifi", signal, 14);
	if (glyph) {
		NSSize gs = glyph.size;
		CGFloat scale = MIN(16.0 / gs.width, 16.0 / gs.height);
		NSSize target = NSMakeSize(floor(gs.width * scale), floor(gs.height * scale));
		NSRect rect = NSMakeRect((24 - target.width) / 2, (24 - target.height) / 2, target.width, target.height);
		if (connected) {
			NSImage* white = WhiteSymbolImage(glyph);
			[white drawInRect:rect];
		} else
			[glyph drawInRect:rect];
	}
	[image unlockFocus];
	[image setTemplate:!connected];
	return image;
}
// Menu rows are custom views so their accessory icons line up with the
// submenu arrow column at the trailing edge of the menu.
@interface WiFiMenuRowView : NSView
@property(strong) NSTextField* label;
@property(strong) NSImageView *iconView, *accessoryView;
@property(strong) NSImage *wifiWhite, *accessoryWhite;
@property(assign) BOOL connected;
- (instancetype)initWithName:(NSString*)name signal:(double)signal connected:(BOOL)connected accessory:(NSInteger)accessory width:(CGFloat)width;
@end
@implementation WiFiMenuRowView
- (instancetype)initWithName:(NSString*)name signal:(double)signal connected:(BOOL)connected accessory:(NSInteger)accessory width:(CGFloat)width {
	self = [super initWithFrame:NSMakeRect(0, 0, width, 32)];
	self.autoresizingMask = NSViewWidthSizable;
	_connected = connected;
	_label = [[NSTextField alloc] initWithFrame:NSZeroRect];
	_label.bezeled = NO;
	_label.editable = NO;
	_label.selectable = NO;
	_label.drawsBackground = NO;
	_label.bordered = NO;
	_label.focusRingType = NSFocusRingTypeNone;
	_label.font = [NSFont menuFontOfSize:0];
	_label.stringValue = name;
	_label.textColor = NSColor.labelColor;
	_label.lineBreakMode = NSLineBreakByTruncatingTail;
	_label.maximumNumberOfLines = 1;
	[self addSubview:_label];
	_iconView = [[NSImageView alloc] initWithFrame:NSZeroRect];
	_iconView.image = SavedWiFiIcon(signal, connected);
	_iconView.imageScaling = NSImageScaleProportionallyDown;
	[self addSubview:_iconView];
	_wifiWhite = WhiteSymbolImage(WiFiStateImage(@"wifi", signal, 14));
	_accessoryView = [[NSImageView alloc] initWithFrame:NSZeroRect];
	NSImage* acc = nil;
	if (accessory == 1) {
		acc = [NSImage imageWithSystemSymbolName:@"chevron.right" accessibilityDescription:nil];
		NSImageSymbolConfiguration* c = [NSImageSymbolConfiguration configurationWithPointSize:12 weight:NSFontWeightSemibold scale:NSImageSymbolScaleMedium];
		if (c)
			acc = [acc imageWithSymbolConfiguration:c];
	} else if (accessory == 2) {
		acc = [NSImage imageWithSystemSymbolName:@"lock.fill" accessibilityDescription:nil];
		NSImageSymbolConfiguration* c = [NSImageSymbolConfiguration configurationWithPointSize:12 weight:NSFontWeightMedium scale:NSImageSymbolScaleMedium];
		if (c)
			acc = [acc imageWithSymbolConfiguration:c];
	}
	if (acc) {
		[acc setTemplate:YES];
		_accessoryWhite = WhiteSymbolImage(acc);
		_accessoryView.image = acc;
		_accessoryView.imageScaling = NSImageScaleProportionallyUpOrDown;
		_accessoryView.contentTintColor = NSColor.secondaryLabelColor;
		[self addSubview:_accessoryView];
	}
	return self;
}
- (void)layout {
	[super layout];
	CGFloat width = NSWidth(self.bounds);
	_iconView.frame = NSMakeRect(14, 4, 24, 24);
	_label.frame = NSMakeRect(44, 8, MAX(0, width - 84), 16);
	_accessoryView.frame = NSMakeRect(width - 27, 9, 14, 14);
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
	(void)event;
	return YES;
}
- (void)mouseDown:(NSEvent*)event {
	(void)event;
}
- (void)mouseUp:(NSEvent*)event {
	NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
	NSMenuItem* item = self.enclosingMenuItem;
	if (!NSPointInRect(point, self.bounds)) {
		[item.menu cancelTracking];
		return;
	}
	if (!item.enabled)
		return;
	NSMenu* menu = item.menu;
	NSMenu* sub = item.submenu;
	SEL action = item.action;
	id target = item.target;
	if (sub) {
		NSPoint screen = [NSEvent mouseLocation];
		[menu cancelTracking];
		[sub popUpMenuPositioningItem:nil atLocation:screen inView:nil];
		return;
	}
	[menu cancelTracking];
	if (action)
		[NSApp sendAction:action to:target from:item];
}
- (void)drawRect:(NSRect)dirtyRect {
	NSMenuItem* item = self.enclosingMenuItem;
	BOOL highlighted = item.highlighted && item.enabled;
	if (highlighted) {
		NSBezierPath* selection = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 5, 1) xRadius:5 yRadius:5];
		[NSColor.selectedMenuItemColor setFill];
		[selection fill];
	}
	_label.textColor = highlighted ? NSColor.selectedMenuItemTextColor : (item.enabled ? NSColor.labelColor : NSColor.disabledControlTextColor);
	_iconView.hidden = highlighted;
	_accessoryView.hidden = highlighted;
	_iconView.contentTintColor = _connected ? nil : (item.enabled ? NSColor.secondaryLabelColor : NSColor.disabledControlTextColor);
	_accessoryView.contentTintColor = item.enabled ? NSColor.secondaryLabelColor : NSColor.disabledControlTextColor;
	if (highlighted) {
		if (_wifiWhite) {
			NSRect r = _iconView.frame;
			NSSize sz = _wifiWhite.size;
			CGFloat sc = MIN(16.0 / sz.width, 16.0 / sz.height);
			NSSize t = NSMakeSize(sz.width * sc, sz.height * sc);
			[_wifiWhite drawInRect:NSMakeRect(NSMidX(r) - t.width / 2, NSMidY(r) - t.height / 2, t.width, t.height)];
		}
		if (_accessoryWhite) {
			NSRect r = _accessoryView.frame;
			NSSize sz = _accessoryWhite.size;
			CGFloat sc = MIN(NSWidth(r) / sz.width, NSHeight(r) / sz.height);
			NSSize t = NSMakeSize(sz.width * sc, sz.height * sc);
			[_accessoryWhite drawInRect:NSMakeRect(NSMidX(r) - t.width / 2, NSMidY(r) - t.height / 2, t.width, t.height)];
		}
	}
	[super drawRect:dirtyRect];
}
@end

// Match the visible leading/trailing edges of the existing native
// NSMenuItem.separatorItem above Saved Networks. The separator itself is
// intentionally left untouched; only the toggle row content is inset.
static const CGFloat kWiFiToggleRowHorizontalInset = 12.0;
// The custom heading text has a ~3 pt visible left side-bearing; offset its
// frame so the first rendered glyph lands on the existing native separator edge.
static const CGFloat kNearbyNetworksHeadingFrameInset = 12.0;

// A native AppKit switch gives the status menu the same compact Wi-Fi row
// used by macOS settings: label on the leading edge, switch on the trailing edge.
@interface WiFiToggleMenuRowView : NSView
@property(strong) NSTextField* label;
@property(strong) NSSwitch* toggle;
- (instancetype)initWithEnabled:(BOOL)enabled known:(BOOL)known controlEnabled:(BOOL)controlEnabled target:(id)target action:(SEL)action width:(CGFloat)width;
- (void)updateEnabledState:(BOOL)enabled known:(BOOL)known controlEnabled:(BOOL)controlEnabled;
@end
@implementation WiFiToggleMenuRowView
- (instancetype)initWithEnabled:(BOOL)enabled known:(BOOL)known controlEnabled:(BOOL)controlEnabled target:(id)target action:(SEL)action width:(CGFloat)width {
	self = [super initWithFrame:NSMakeRect(0, 0, width, 33)];
	if (!self)
		return nil;
	self.autoresizingMask = NSViewWidthSizable;
	_label = [NSTextField labelWithString:L(@"Wi-Fi")];
	_label.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
	_label.textColor = NSColor.labelColor;
	[self addSubview:_label];
	_toggle = [[NSSwitch alloc] initWithFrame:NSZeroRect];
	_toggle.controlSize = NSControlSizeRegular;
	_toggle.target = target;
	_toggle.action = action;
	_toggle.accessibilityLabel = L(@"Wi-Fi");
	[_toggle sizeToFit];
	[self addSubview:_toggle];
	[self updateEnabledState:enabled known:known controlEnabled:controlEnabled];
	return self;
}
- (void)updateEnabledState:(BOOL)enabled known:(BOOL)known controlEnabled:(BOOL)controlEnabled {
	_toggle.state = (known && enabled) ? NSControlStateValueOn : NSControlStateValueOff;
	_toggle.enabled = known && controlEnabled;
	_toggle.accessibilityValue = !known ? L(@"Wi-Fi control unavailable") : (enabled ? L(@"Wi-Fi: On") : L(@"Wi-Fi: Off"));
	_toggle.accessibilityHelp = !known ? L(@"Wi-Fi control unavailable") : (enabled ? L(@"Turn Wi-Fi Off") : L(@"Turn Wi-Fi On"));
	_label.textColor = known && controlEnabled ? NSColor.labelColor : NSColor.disabledControlTextColor;
	[self setNeedsLayout:YES];
}
- (void)layout {
	[super layout];
	[_toggle sizeToFit];
	NSSize switchSize = _toggle.frame.size;
	if (switchSize.width <= 0 || switchSize.height <= 0)
		switchSize = NSMakeSize(40, 22);
	CGFloat width = NSWidth(self.bounds), height = NSHeight(self.bounds);
	// Both controls align with the native separator edges above Saved Networks.
	const CGFloat inset = kWiFiToggleRowHorizontalInset;
	const CGFloat gap = 7.0;
	_label.frame = NSMakeRect(inset, floor((height - 20) / 2), MAX(0, width - inset - switchSize.width - inset - gap), 20);
	_toggle.frame = NSMakeRect(MAX(inset, width - inset - switchSize.width), floor((height - switchSize.height) / 2), switchSize.width, switchSize.height);
}
@end

@interface MenuTextRowView : NSView
@property(strong) NSTextField* label;
- (instancetype)initWithTitle:(NSString*)title width:(CGFloat)width;
@end
@implementation MenuTextRowView
- (instancetype)initWithTitle:(NSString*)title width:(CGFloat)width {
	self = [super initWithFrame:NSMakeRect(0, 0, width, 22)];
	self.autoresizingMask = NSViewWidthSizable;
	_label = [[NSTextField alloc] initWithFrame:NSZeroRect];
	_label.bezeled = NO;
	_label.editable = NO;
	_label.selectable = NO;
	_label.drawsBackground = NO;
	_label.bordered = NO;
	_label.focusRingType = NSFocusRingTypeNone;
	_label.font = [NSFont menuFontOfSize:0];
	_label.stringValue = title;
	_label.textColor = NSColor.labelColor;
	_label.lineBreakMode = NSLineBreakByTruncatingTail;
	_label.maximumNumberOfLines = 1;
	[self addSubview:_label];
	return self;
}
- (void)layout {
	[super layout];
	_label.frame = NSMakeRect(14, 3, MAX(0, NSWidth(self.bounds) - 28), 16);
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
	(void)event;
	return YES;
}
- (void)mouseDown:(NSEvent*)event {
	(void)event;
}
- (void)mouseUp:(NSEvent*)event {
	NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
	NSMenuItem* item = self.enclosingMenuItem;
	if (!NSPointInRect(p, self.bounds)) {
		[item.menu cancelTracking];
		return;
	}
	if (!item.enabled)
		return;
	NSMenu* m = item.menu;
	SEL a = item.action;
	id t = item.target;
	[m cancelTracking];
	if (a)
		[NSApp sendAction:a to:t from:item];
}
- (void)drawRect:(NSRect)dirtyRect {
	NSMenuItem* item = self.enclosingMenuItem;
	BOOL h = item.highlighted && item.enabled;
	if (h) {
		NSBezierPath* s = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 5, 0) xRadius:5 yRadius:5];
		[NSColor.selectedMenuItemColor setFill];
		[s fill];
	}
	_label.textColor = h ? NSColor.selectedMenuItemTextColor : (item.enabled ? NSColor.labelColor : NSColor.disabledControlTextColor);
	[super drawRect:dirtyRect];
}
@end
@interface Controller : NSObject <NSApplicationDelegate, NSMenuDelegate, NSWindowDelegate, NSTextFieldDelegate> {
	NSWindow* _window;
	NSStatusItem* _statusItem;
	NSMenu* _statusMenu;
	NSPopUpButton* _networks;
	NSSecureTextField* _password;
	NSTextField *_status, *_statusHeading;
	NSButton *_connect, *_disconnect, *_refresh, *_copyNetworkDetails, *_launchAtLogin, *_showTrafficRate;
	NSMenuItem* _wifiToggleMenuItem;
	AthApp::TrafficRate _trafficRate;
	NSTimeInterval _lastTrafficSampleAt;
	BOOL _trafficRateAvailable, _trafficLinkUp, _scanCancelRequested, _wifiEnabled, _wifiEnabledKnown, _wifiEnableScanPending, _wifiRuntimeActive, _wifiNetworkAvailable, _kickRecoveryPending;
	uint64_t _trafficServiceID;
	unsigned _trafficReadError;
	NSProgressIndicator* _networkScanSpinner;
	NSMutableArray<NSData*>* _rows;
	NSTimer* _timer;
	io_connect_t _driver;
	AthSecurity::Supplicant<MacCrypto> _supplicant;
	uint8_t _pending[160];
	size_t _pendingLength;
	uint8_t _pendingRekeyKeys[AthSecurity::Supplicant<MacCrypto>::keyPayloadLength];
	uint32_t _pendingRekeyOperation;
	NSData *_pendingSSID, *_connectedSSID, *_pendingSwitchSSID, *_switchPreferredSSID, *_pendingSwitchRow;
	AthApp::NetworkSecurity _connectedSecurity, _pendingSwitchSecurity;
	AthControl::Request _pendingConnectRetryRequest;
	AthApp::NetworkSecurity _connectRetrySecurity;
	BOOL _connectRetryActive;
	NSUInteger _connectRetryAttempts;
	// Passwords live only in mutable buffers that are wiped at every exit from
	// the connection flow. The UI field is cleared immediately after reading.
	NSMutableData *_passwordForSave, *_pendingSwitchPassword, *_pendingConnectPassword;
	// An intentional switch stays sticky for the next priority-based auto
	// reconnect; AP-kick recovery retries the dropped SSID first and only then
	// falls back to the strongest other saved net.
	NSDate* _switchPreferredUntil;
	// Saved networks an automatic reconnect must not retry: a failed target is
	// excluded so the recovery can reach the remaining saved networks before
	// the panel opens. Cleared on a successful authorization.
	NSMutableArray<NSData*>* _autoConnectExcluded;
	// YES only while a failure can be attributed to the automatic reconnect
	// path (set right before connect:nil there, consumed by the next
	// failConnection or cleared on success/manual entry). A user-initiated
	// connect failure must always reach the password panel instead.
	BOOL _connectFromRecovery;
	// YES while the settings window is showing the wrong-password re-entry
	// prompt; the panel closes itself once the new password authorizes. A
	// manual window open clears the attribution so user-opened panels stay.
	BOOL _promptPanelOpen;
	// Guards the cached-rows retry after an AP kick: the first kick recovery
	// reconnects straight from the rows of the last full scan; if that attempt
	// fails too, the next kick failure falls back to a fresh sweep. Cleared on
	// the refresh path and on link authorization.
	BOOL _kickCacheRetryDone;
	// After an AP kick the dropped SSID is retried once before switching to
	// another saved network: a transient kick must not move the user to a
	// different SSID. Cleared on link authorization and on manual connect.
	BOOL _kickOriginRetried;
	// The network lost on an AP kick is avoided while another saved network is
	// available; if no alternative exists, kick recovery retries this network.
	NSData* _kickRecoveryExcludedSSID;
	BOOL _stationDFS;
	NSTimeInterval _scanStartedAt, _pendingEAPOLSince;
	uint32_t _lastScanResultCount;
	NSTimeInterval _wakeNextCheckAt, _wakeDeadline;
	NSTimeInterval _lastPanelScanAt, _panelScanRetryAt;
	NSTimeInterval _lastSignalQueryAt;
	int32_t _signalDbm;
	NSUInteger _wakeRestartAttempts, _wakeScanAttempts, _wakeDisconnectAttempts;
	NSUInteger _autoRecoveryGenerations;
	BOOL _wakeFreshScan, _wakeScanIssued, _wakeDisconnectIssued, _manualDisconnect;
	NSUInteger _panelScanRetries, _statusIconCycle;
	BOOL _statusIconAnimating;
	BOOL _disconnecting, _rekeyKeysReady, _rekeyResponsePending, _securityHold;
	BOOL _session, _secure, _keysSubmitted, _m4Sent, _authorized, _failed, _scanInProgress, _waitingForDriver, _waitingForInitialScan, _autoConnectAttempted, _didSaveCredentials, _menuShowsConnected,
		_wakeRecoveryPending, _wakeRestartIssued;
}
- (void)updateMenuProgress:(NSString*)text;
- (void)rebuildStatusMenu;
- (void)updateStatusIcon;
- (void)resetTrafficRate;
- (void)sampleTrafficRateForStatus:(const AthControl::Response&)status;
- (void)toggleTrafficRate:(id)sender;
- (void)toggleWiFiEnabled:(id)sender;
- (void)updateWiFiEnabledControl:(BOOL)runtimeActive;
- (void)updateScanSpinner;
- (void)clearRekeyState;
- (void)clearPasswordField;
- (void)clearPasswordForSave;
- (void)clearPendingSwitchPassword;
- (void)clearPendingConnectPassword;
- (void)discardConnectSecrets;
- (NSMutableData*)takeEnteredPassword;
- (NSMutableData*)takeConnectionPasswordForSSID:(NSData*)ssid;
- (BOOL)hasSavedPasswordForSSID:(NSData*)ssid;
- (NSMutableData*)copySavedPasswordForSSID:(NSData*)ssid;
- (void)resetPasswordControlsForRow:(NSData*)data;
- (kern_return_t)openDriver;
- (void)beginRecoveryWithHeading:(NSString*)heading message:(NSString*)message;
- (void)requestSafeAdapterRestartAt:(NSTimeInterval)now;
- (void)workspaceDidWake:(NSNotification*)note;
- (void)recoverAfterWake;
- (void)initialScanOrLoad;
- (void)loadNetworksProgressive:(BOOL)progressive;
- (void)autoScanForPanel;
- (NSAttributedString*)networkTitleForSSID:(NSString*)ssid needsPassword:(BOOL)needsPassword width:(CGFloat)width;
- (BOOL)networkData:(NSData*)candidate isBetterThan:(NSData*)current;
- (NSInteger)rowIndexForSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security;
- (BOOL)selectNetworkForSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security;
- (BOOL)connectPreferredSavedNetwork:(BOOL)exhaustedUI;
- (BOOL)retryKickedSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security;
- (BOOL)connectKickRecoveryNetwork:(BOOL)exhaustedUI;
- (BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignal excludingSSID:(NSData*)excludedSSID exhaustedUI:(BOOL)exhaustedUI;
- (void)scheduleConnectRetry;
- (void)checkConnectRetry;
- (void)selectNetworkData:(NSData*)data;
- (void)runAfterMenuTracking:(dispatch_block_t)action;
- (void)selectNetworkFromMenuData:(NSData*)data;
- (void)connectSavedProfile:(NSDictionary*)profile;
- (void)copySelectedNetworkDetails:(id)sender;
- (NSString*)networkDisplayName:(NSData*)data;
@end
@implementation Controller
- (void)clearRekeyState {
	AthSecurity::wipe(_pendingRekeyKeys, sizeof(_pendingRekeyKeys));
	_pendingRekeyOperation = 0;
	_rekeyKeysReady = NO;
	_rekeyResponsePending = NO;
	_securityHold = NO;
	_pendingEAPOLSince = 0;
}
- (void)clearPasswordField {
	// Replacing the field value releases AppKit's text storage; any temporary
	// NSString obtained by stringValue is confined to takeEnteredPassword.
	if (_password.stringValue.length)
		_password.stringValue = @"";
}
- (void)clearPasswordForSave {
	AthAppPasswordWipeData(_passwordForSave);
	_passwordForSave = nil;
}
- (void)clearPendingSwitchPassword {
	AthAppPasswordWipeData(_pendingSwitchPassword);
	_pendingSwitchPassword = nil;
}
- (void)clearPendingConnectPassword {
	AthAppPasswordWipeData(_pendingConnectPassword);
	_pendingConnectPassword = nil;
}
- (void)discardConnectSecrets {
	[self clearPasswordField];
	[self clearPendingConnectPassword];
}
- (NSMutableData*)takeEnteredPassword {
	@autoreleasepool {
		NSMutableData* password = AthAppPasswordDataFromString(_password.stringValue);
		_password.stringValue = @"";
		return password;
	}
}
- (NSMutableData*)takeConnectionPasswordForSSID:(NSData*)ssid {
	NSMutableData* entered = [self takeEnteredPassword];
	NSMutableData* pending = _pendingConnectPassword;
	_pendingConnectPassword = nil;
	if (entered.length) {
		AthAppPasswordWipeData(pending);
		return entered;
	}
	AthAppPasswordWipeData(entered);
	if (pending.length)
		return pending;
	AthAppPasswordWipeData(pending);
	return [self copySavedPasswordForSSID:ssid];
}
- (BOOL)hasSavedPasswordForSSID:(NSData*)ssid {
	if (!ssid.length)
		return NO;
	for (NSDictionary* base in SSIDKeychainReadQueries(ssid)) {
		NSMutableDictionary* query = [base mutableCopy];
		query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
		// Existence check only: callers fetch the secret when starting a connection.
		OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, nullptr);
		if (status == errSecSuccess)
			return YES;
		if (status != errSecItemNotFound)
			NSLog(@"Ath10kConnectivity: [connection] keychain-presence status=%d data-protection=%u", (int)status,
			      (query[(__bridge id)kSecUseDataProtectionKeychain] != nil));
	}
	return NO;
}
- (NSMutableData*)copySavedPasswordForSSID:(NSData*)ssid {
	if (!ssid.length)
		return nil;
	for (NSDictionary* base in SSIDKeychainReadQueries(ssid)) {
		NSMutableDictionary* query = [base mutableCopy];
		query[(__bridge id)kSecReturnData] = @YES;
		query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
		CFTypeRef result = nullptr;
		OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
		if (status == errSecSuccess && result) {
			NSMutableData* password = nil;
			if (CFGetTypeID(result) == CFDataGetTypeID()) {
				CFDataRef data = (CFDataRef)result;
				password = AthAppPasswordCopyData((__bridge NSData*)data);
			}
			CFRelease(result);
			return password;
		}
		if (result)
			CFRelease(result);
		if (status != errSecItemNotFound)
			NSLog(@"Ath10kConnectivity: [connection] keychain-read status=%d data-protection=%u", (int)status,
			      (query[(__bridge id)kSecUseDataProtectionKeychain] != nil));
	}
	return nil;
}
- (void)resetPasswordControlsForRow:(NSData*)data {
	(void)data;
	[self clearPasswordField];
	[self clearPendingConnectPassword];
}
- (kern_return_t)call:(uint32_t)op request:(AthControl::Request*)input response:(AthControl::Response*)output {
	AthControl::Request empty{};
	if (!input)
		input = &empty;
	input->operation = op;
	AthControl::Response temporary{};
	if (!output)
		output = &temporary;
	size_t size = sizeof(*output);
	kern_return_t r = IOConnectCallStructMethod(_driver, 0, input, sizeof(*input), output, &size);
	if (r == KERN_SUCCESS && (size != sizeof(*output) || output->version != AthControl::version || output->length > sizeof(output->data)))
		return kIOReturnBadMessageID;
	return r;
}
- (void)fail:(NSString*)message {
	_statusHeading.stringValue = L(@"Connection failed");
	_status.stringValue = message;
	_failed = YES;
	_connectRetryActive = NO;
	_pendingLength = 0;
	_scanInProgress = NO;
	_scanCancelRequested = NO;
	_waitingForInitialScan = NO;
	_refresh.title = L(@"Scan again");
	[self updateScanSpinner];
	[self resetTrafficRate];
	BOOL resetDriver = _session;
	if (resetDriver) {
		AthControl::Response status{};
		kern_return_t result = [self call:AthControl::Status request:nullptr response:&status];
		if (!result && status.stage != 0 && !(status.flags & 64))
			[self call:AthControl::Cancel request:nullptr response:nullptr];
		if (_driver) {
			IOServiceClose(_driver);
			_driver = 0;
		}
	}
	_session = NO;
	_disconnecting = NO;
	_secure = NO;
	_keysSubmitted = NO;
	_m4Sent = NO;
	_authorized = NO;
	_menuShowsConnected = NO;
	_connectedSSID = nil;
	_supplicant.reset();
	AthSecurity::wipe(_pending, sizeof(_pending));
	[self clearRekeyState];
	[self clearPasswordField];
	[self clearPasswordForSave];
	[self clearPendingSwitchPassword];
	[self clearPendingConnectPassword];
	_pendingSSID = nil;
	_kickRecoveryExcludedSSID = nil;
	_disconnect.enabled = NO;
	if (resetDriver)
		[self openDriver];
	if (_driver) {
		_connect.enabled = !_waitingForDriver && !_wakeRecoveryPending;
		_networks.enabled = YES;
		_password.enabled = YES;
		_refresh.enabled = YES;
	}
	[self updateMenuProgress:message];
	[self rebuildStatusMenu];
}
// A saved network that fails before authorization usually means the password
// changed on the AP. Prompt for that exact saved network first, including
// automatic reconnect attempts, so Wi-Fi Settings opens with the clicked or
// attempted entry selected and an empty password field. AP-side failures
// (kicked/rejected) keep the automatic recovery path instead.
- (void)failConnection:(NSString*)message ssid:(NSData*)ssid security:(AthApp::NetworkSecurity)security apKick:(BOOL)apKick {
	// A session that reached link authorization was using a working password;
	// losing it afterwards is the AP dropping the client, never a password
	// problem. The AP can also drop the client before authorization (a deauth
	// arriving during a rapid re-association); apKick covers that case.
	// _authorized must be read before fail: clears it.
	BOOL wasAuthorized = _authorized;
	BOOL fromRecovery = _connectFromRecovery;
	_connectFromRecovery = NO;
	[self fail:message];
	// Connection-domain failures leave a healthy driver behind. Do not park the
	// UI in the terminal failed state (empty list, disabled switch): let tick
	// resume reading a healthy Status immediately.
	_failed = NO;
	[self rebuildStatusMenu];
	BOOL prompt = !wasAuthorized && !apKick && IsCredentialFailureMessage(message) && ssid.length && [self hasSavedPasswordForSSID:ssid] && [self selectNetworkForSSID:ssid security:security];
	NSLog(@"Ath10kConnectivity: [connection] connect-failed prompt=%d authorized=%d ap-kick=%d", prompt ? 1 : 0, wasAuthorized ? 1 : 0, apKick ? 1 : 0);
	// The AP dropped the session before or after authorization. Retry the
	// dropped SSID once first; if that fails, prefer the strongest other saved
	// network and retry the kicked one only when no alternative is connectable.
	// The panel opens when none is available (decided in loadNetworks after the
	// fresh scan).
	if (wasAuthorized || apKick) {
		_autoConnectAttempted = NO;
		[_autoConnectExcluded removeAllObjects];
		_kickRecoveryPending = YES;
		_kickRecoveryExcludedSSID = ssid.length ? [ssid copy] : nil;
		// Retry the dropped SSID once before switching: a transient kick or a
		// re-association must not move the user onto another saved SSID. Only
		// when this retry fails does kick recovery pick another network.
		if (!_kickOriginRetried && !_pendingSwitchSSID.length && [self retryKickedSSID:ssid security:security])
			return;
		// The rows of the last full scan are seconds old: retry the best
		// alternative immediately instead of waiting a fresh sweep. If this
		// cached attempt fails too, kick recovery falls back to a fresh scan.
		if (!_kickCacheRetryDone && !_pendingSwitchSSID.length && [self connectKickRecoveryNetwork:NO]) {
			_kickCacheRetryDone = YES;
			return;
		}
		_kickCacheRetryDone = NO;
		[self refresh:nil];
		return;
	}
	// Password-class failures on a saved network must stop here and let the
	// user correct the password for the network that was actually attempted.
	if (prompt) {
		[self resetPasswordControlsForRow:_networks.selectedItem.representedObject];
		[self showWindow:nil];
		_promptPanelOpen = YES;
		[_window makeFirstResponder:_password];
		_statusHeading.stringValue = L(@"Password may have changed");
		_status.stringValue = [NSString stringWithFormat:L(@"Could not connect to %@ with the saved password. Enter the new password, then click Connect."), SSIDDisplay(ssid) ?: L(@"network")];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	// Non-promptable automatic-reconnect failures still exclude the failed
	// target and try the remaining saved networks.
	if (fromRecovery && ssid.length) {
		if (!_autoConnectExcluded)
			_autoConnectExcluded = [NSMutableArray array];
		if (![_autoConnectExcluded containsObject:ssid])
			[_autoConnectExcluded addObject:ssid];
		NSLog(@"Ath10kConnectivity: [connection] auto-reconnect-excluded total=%lu", (unsigned long)_autoConnectExcluded.count);
		_autoConnectAttempted = NO;
		_kickRecoveryPending = YES;
		// Retry the remaining candidates from the same cached rows: the last
		// full scan is seconds old and a fresh sweep adds nothing but delay.
		// After a kick the dropped SSID was already retried, so the fallback
		// picks the strongest remaining saved network instead of priority order.
		// When every candidate is excluded the exhausted path opens the panel.
		if (!_pendingSwitchSSID.length) {
			if (_kickRecoveryExcludedSSID.length)
				[self connectKickRecoveryNetwork:YES];
			else
				[self connectPreferredSavedNetwork:YES];
		}
		return;
	}
}
- (void)controlTextDidChange:(NSNotification*)notification {
	if (notification.object != _password)
		return;
	// The saved-password prompt describes the previous attempt. It becomes
	// misleading the moment the user starts typing the new password.
	if ([_statusHeading.stringValue isEqualToString:L(@"Password may have changed")])
		_status.stringValue = @"";
}
- (NSData*)ssidForRow:(const uint8_t*)b {
	return b[0] ? [NSData dataWithBytes:b + 8 length:b[0]] : nil;
}
- (void)refreshStationDFS {
	AthControl::Response info{};
	_stationDFS = ![self call:AthControl::Info request:nullptr response:&info] && AthApp::stationDFS(info);
}
- (NSString*)securityForRow:(const uint8_t*)b length:(NSUInteger)length {
	AthApp::BSSView view;
	if (!view.parse(b, length))
		return L(@"Unsupported security");
	const auto security = AthApp::networkSecurity(b, length);
	if (security == AthApp::Open)
		return L(@"Open");
	if (security == AthApp::WPA2CCMP)
		return L(@"WPA2 AES");
	if (security == AthApp::WPA2TKIPGroup)
		return L(@"WPA2 AES · TKIP group");
	return L(@"Unsupported security");
}
- (NSDictionary*)keychainQueryForSSID:(NSData*)ssid {
	return SSIDKeychainQuery(ssid);
}
- (BOOL)savePassword:(NSData*)password forSSID:(NSData*)ssid {
	if (!password.length)
		return NO;
	NSDictionary* values = @{(__bridge id)kSecValueData : password};
	// 目标：数据保护钥匙串 + 仅本机可读（不随 iCloud 钥匙串同步）。
	NSDictionary* query = [self keychainQueryForSSID:ssid];
	OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)values);
	if (status == errSecItemNotFound) {
		NSMutableDictionary* item = [query mutableCopy];
		[item addEntriesFromDictionary:values];
		item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
		status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
	}
	NSLog(@"Ath10kConnectivity: [connection] keychain-write status=%d data-protection=1", (int)status);
	if (status == errSecSuccess) {
		// 迁移完成：清掉旧服务与文件型回退条目，避免同一口令留多份副本。
		for (NSDictionary* cleanup in SSIDKeychainMigrationQueries(ssid)) {
			OSStatus legacy = SecItemDelete((__bridge CFDictionaryRef)cleanup);
			if (!SSIDDeletionSucceeded(legacy))
				NSLog(@"Ath10kConnectivity: [connection] keychain-legacy-cleanup status=%d", (int)legacy);
		}
		return YES;
	}
	// data protection 不可用（例如缺少对应签名）时退回当前服务的文件型钥匙串，
	// 保证保存能力不因迁移丢失，也不写回上游命名空间。
	NSDictionary* legacyQuery = SSIDKeychainFallbackQuery(ssid);
	status = SecItemUpdate((__bridge CFDictionaryRef)legacyQuery, (__bridge CFDictionaryRef)values);
	if (status == errSecItemNotFound) {
		NSMutableDictionary* item = [legacyQuery mutableCopy];
		[item addEntriesFromDictionary:values];
		item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleWhenUnlocked;
		status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
	}
	NSLog(@"Ath10kConnectivity: [connection] keychain-write-legacy status=%d data-protection=0", (int)status);
	return status == errSecSuccess;
}
- (OSStatus)deleteSavedPasswordForSSID:(NSData*)ssid {
	if (!ssid.length)
		return errSecParam;
	// 当前服务的数据保护条目、文件型回退，以及旧服务的两种条目都要删。
	unsigned failures = 0;
	OSStatus firstError = errSecSuccess;
	for (NSDictionary* query in SSIDKeychainReadQueries(ssid)) {
		OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query);
		if (!SSIDDeletionSucceeded(status)) {
			if (!failures)
				firstError = status;
			++failures;
		}
	}
	NSLog(@"Ath10kConnectivity: [connection] keychain-delete failures=%u", failures);
	return failures ? firstError : errSecSuccess;
}
- (NSArray<NSDictionary*>*)savedProfiles {
	NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
	return SSIDVersionedProfiles([defaults objectForKey:@"Ath10kNetworkProfiles"], [defaults arrayForKey:@"Ath10kSavedNetworks"], [defaults objectForKey:@"Ath10kLastSSID"]);
}
- (AthApp::NetworkSecurity)savedSecurity:(NSData*)ssid {
	return static_cast<AthApp::NetworkSecurity>(SSIDProfileSecurity([self savedProfiles], ssid));
}
- (NSArray<NSData*>*)savedNetworks {
	NSMutableArray<NSData*>* ssids = [NSMutableArray array];
	for (NSDictionary* profile in [self savedProfiles])
		[ssids addObject:profile[@"ssid"]];
	return ssids;
}
- (void)storeProfiles:(NSArray<NSDictionary*>*)profiles {
	NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
	// An explicit empty array is authoritative: never resurrect legacy profiles.
	[defaults setObject:profiles forKey:@"Ath10kNetworkProfiles"];
	[defaults removeObjectForKey:@"Ath10kSavedNetworks"];
	[defaults removeObjectForKey:@"Ath10kLastSSID"];
}
- (void)storeSavedNetworks:(NSArray<NSData*>*)ssids {
	NSArray<NSDictionary*>* old = [self savedProfiles];
	NSMutableArray<NSDictionary*>* stored = [NSMutableArray array];
	for (NSData* ssid in ssids)
		[stored addObject:@{@"version" : @1, @"ssid" : ssid, @"security" : @(SSIDProfileSecurity(old, ssid))}];
	[self storeProfiles:stored];
}
- (void)prioritizeSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security {
	if (!ssid.length || !AthApp::usableSecurity(security))
		return;
	NSMutableArray<NSDictionary*>* profiles = [NSMutableArray arrayWithObject:@{@"version" : @1, @"ssid" : ssid, @"security" : @((NSUInteger)security)}];
	for (NSDictionary* profile in [self savedProfiles])
		if (![profile[@"ssid"] isEqual:ssid])
			[profiles addObject:profile];
	[self storeProfiles:profiles];
}
- (void)forgetSSID:(NSData*)ssid {
	if (!ssid.length)
		return;
	OSStatus status = [self deleteSavedPasswordForSSID:ssid];
	if (!SSIDDeletionSucceeded(status)) {
		_statusHeading.stringValue = L(@"Could not forget network");
		_status.stringValue = [NSString stringWithFormat:L(@"Keychain could not delete the saved password (error %d). The saved network was retained. Please try again."), (int)status];
		[self showWindow:nil];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	NSMutableArray<NSData*>* profiles = [[self savedNetworks] mutableCopy];
	[profiles removeObject:ssid];
	[self storeSavedNetworks:profiles];
	[self rebuildStatusMenu];
}
- (NSInteger)rowIndexForSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security {
	for (NSUInteger i = 0; i < _rows.count; ++i) {
		NSData* data = _rows[i];
		const uint8_t* b = static_cast<const uint8_t*>(data.bytes);
		if ([[self ssidForRow:b] isEqualToData:ssid] && AthApp::networkSecurity(b, data.length) == security)
			return (NSInteger)i;
	}
	return NSNotFound;
}
- (BOOL)selectNetworkForSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security {
	NSInteger row = [self rowIndexForSSID:ssid security:security];
	if (row == NSNotFound)
		return NO;
	NSData* data = _rows[(NSUInteger)row];
	[self selectNetworkData:data];
	return _networks.selectedItem.representedObject == data;
}
- (void)selectNetworkData:(NSData*)data {
	if (!data)
		return;
	NSArray<NSMenuItem*>* items = _networks.itemArray;
	for (NSUInteger i = 0; i < items.count; ++i)
		if (items[i].representedObject == data) {
			[_networks selectItemAtIndex:(NSInteger)i];
			_copyNetworkDetails.enabled = YES;
			return;
		}
}
- (void)networkSelectionChanged:(id)sender {
	(void)sender;
	NSData* data = _networks.selectedItem.representedObject;
	if (![data isKindOfClass:NSData.class] || [_rows indexOfObjectIdenticalTo:data] == NSNotFound)
		return;
	_copyNetworkDetails.enabled = YES;
	const uint8_t* b = (const uint8_t*)data.bytes;
	NSData* ssid = [self ssidForRow:b];
	[self resetPasswordControlsForRow:data];
	[self refreshStationDFS];
	if (!AthApp::channelSupported(b[40], _stationDFS)) {
		_statusHeading.stringValue = L(@"Channel not supported");
		_status.stringValue = L(@"The driver has not enabled DFS association. Choose a non-DFS channel.");
		return;
	}
	const auto security = AthApp::networkSecurity(b, data.length);
	if (!AthApp::usableSecurity(security)) {
		_statusHeading.stringValue = L(@"Security not supported");
		_status.stringValue = L(@"This driver needs WPA2-Personal with AES/CCMP pairwise. TKIP is supported only for the group key; WPA3, "
								@"required PMF, TKIP-only pairwise, and enterprise networks are unsupported.");
		return;
	}
	if (ssid && AthApp::matchesSavedSecurity([self savedSecurity:ssid], security)) {
		[self connect:sender];
		return;
	}
	_statusHeading.stringValue = L(@"Network selected");
	if (!b[1])
		_status.stringValue = [NSString stringWithFormat:L(@"Selected %@, an open network."), SSIDDisplay(ssid) ?: L(@"network")];
	else
		_status.stringValue = [NSString stringWithFormat:L(@"Selected %@. Enter its WPA2 password."), SSIDDisplay(ssid) ?: L(@"network")];
}
- (BOOL)readWiFiEnabledFromRegistry:(BOOL*)enabled {
	if (!_trafficServiceID)
		return NO;
	io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("Ath10kPCIDevice"));
	if (!service)
		return NO;
	uint64_t actual = 0;
	kern_return_t idResult = IORegistryEntryGetRegistryEntryID(service, &actual);
	BOOL found = (idResult == KERN_SUCCESS && actual == _trafficServiceID && ReadRegistryBoolean(service, CFSTR("Ath10kWiFiEnabled"), enabled));
	IOObjectRelease(service);
	return found;
}
- (void)updateWiFiEnabledControl:(BOOL)runtimeActive {
	_wifiRuntimeActive = runtimeActive;
	if (!_wifiEnabledKnown) {
		BOOL enabled = NO;
		if ([self readWiFiEnabledFromRegistry:&enabled]) {
			_wifiEnabled = enabled;
			_wifiEnabledKnown = YES;
		}
	}
	if (_wifiToggleMenuItem) {
		BOOL canToggle = _wifiEnabledKnown && runtimeActive && !_wakeRecoveryPending && _driver != 0;
		_wifiToggleMenuItem.enabled = canToggle;
		[(WiFiToggleMenuRowView*)_wifiToggleMenuItem.view updateEnabledState:_wifiEnabled known:_wifiEnabledKnown controlEnabled:canToggle];
	}
	[self updateStatusIcon];
}
- (kern_return_t)openDriver {
	if (_driver)
		return KERN_SUCCESS;
	io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("Ath10kPCIDevice"));
	if (!service)
		return kIOReturnNotFound;
	_trafficServiceID = 0;
	[self resetTrafficRate];
	_trafficReadError = 0;
	_wifiEnabledKnown = NO;
	_wifiEnableScanPending = NO;
	_wifiNetworkAvailable = NO;
	kern_return_t result = IOServiceOpen(service, mach_task_self(), AthControl::clientType, &_driver);
	// Capture the exact device matched for this open, not the UserClient or a BSD name.
	if (!result) {
		kern_return_t idResult = IORegistryEntryGetRegistryEntryID(service, &_trafficServiceID);
		if (idResult) {
			_trafficServiceID = 0;
			NSLog(@"Ath10kConnectivity: [traffic] device-id result=0x%x", (unsigned)idResult);
		} else {
			BOOL enabled = NO;
			if (ReadRegistryBoolean(service, CFSTR("Ath10kWiFiEnabled"), &enabled)) {
				_wifiEnabled = enabled;
				_wifiEnabledKnown = YES;
			} else
				NSLog(@"Ath10kConnectivity: [wifi] state-read unavailable");
		}
	}
	IOObjectRelease(service);
	return result;
}
// The driver publishes its WMI runtime state; when the app decides to restart
// the adapter the property still holds the stop reason of the dead runtime —
// the only forensic trace available before the restart overwrites it.
- (NSString*)runtimeStatusFromRegistry {
	io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("Ath10kPCIDevice"));
	if (!service)
		return nil;
	CFTypeRef raw = IORegistryEntryCreateCFProperty(service, CFSTR("Ath10kWMIRuntimeStatus"), kCFAllocatorDefault, 0);
	IOObjectRelease(service);
	NSString* value = nil;
	if (raw && CFGetTypeID(raw) == CFStringGetTypeID())
		value = [NSString stringWithString:(__bridge NSString*)raw];
	if (raw)
		CFRelease(raw);
	return value;
}
- (void)beginRecoveryWithHeading:(NSString*)heading message:(NSString*)message {
	NSString* runtimeStatus = [self runtimeStatusFromRegistry];
	NSLog(@"Ath10kConnectivity: [connection] recovery-start heading=%@ runtime=%@", heading, runtimeStatus ?: @"unknown");
	// Stop the restart churn after the cap: every automatic restart reallocates
	// driver DMA buffers and fragments the IOMMU arena, so repeated cycles make
	// each new probe fail earlier than the last. Manual Retry resets the counter.
	if (_autoRecoveryGenerations >= kAutoRecoveryGenerationsMax) {
		_wakeRecoveryPending = NO;
		_failed = YES;
		_scanInProgress = NO;
		_scanCancelRequested = NO;
		_waitingForInitialScan = NO;
		_statusHeading.stringValue = L(@"Wi-Fi adapter inactive");
		_status.stringValue = L(@"Automatic recovery restarted the adapter several times without success. Use Retry Wi-Fi in the menu bar to try again manually.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
	_wifiNetworkAvailable = NO;
	[self resetTrafficRate];
	[self updateWiFiEnabledControl:NO];
	_wakeRecoveryPending = YES;
	_wakeRestartIssued = NO;
	_wakeRestartAttempts = 0;
	_wakeFreshScan = NO;
	_wakeScanIssued = NO;
	_wakeDisconnectIssued = NO;
	_wakeScanAttempts = 0;
	_wakeDisconnectAttempts = 0;
	_wakeDeadline = now + 120.0;
	_wakeNextCheckAt = now;
	_failed = NO;
	_scanInProgress = NO;
	_scanCancelRequested = NO;
	_waitingForInitialScan = NO;
	_connect.enabled = YES;
	_networks.enabled = YES;
	_password.enabled = YES;
	_refresh.enabled = YES;
	_statusHeading.stringValue = heading;
	_status.stringValue = message;
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)requestSafeAdapterRestartAt:(NSTimeInterval)now {
	AthControl::Request restart{};
	kern_return_t result = [self call:AthControl::Restart request:&restart response:nullptr];
	NSLog(@"Ath10kConnectivity: [connection] restart-request result=0x%x", (unsigned)result);
	if (result) {
		if (result == kIOReturnNotAttached && _driver) {
			IOServiceClose(_driver);
			_driver = 0;
		}
		++_wakeRestartAttempts;
		_wakeNextCheckAt = now + 1.0;
		if (_wakeRestartAttempts >= 3) {
			_wakeRecoveryPending = NO;
			_failed = YES;
			_statusHeading.stringValue = L(@"Safe Wi-Fi restart unavailable");
			_status.stringValue = [NSString stringWithFormat:L(@"Ath10kMac refused a safe adapter restart (0x%x). Restart macOS and try again."), result];
		} else {
			_statusHeading.stringValue = L(@"Retrying safe Wi-Fi restart");
			_status.stringValue = [NSString stringWithFormat:L(@"The driver has not accepted a safe adapter restart yet (0x%x). Retrying…"), result];
		}
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	if (_driver) {
		IOServiceClose(_driver);
		_driver = 0;
	}
	++_autoRecoveryGenerations;
	_wakeRestartIssued = YES;
	_wakeNextCheckAt = now + 1.0;
	_statusHeading.stringValue = L(@"Restarting Wi-Fi safely");
	_status.stringValue = L(@"The adapter is inactive. The driver accepted a safe restart; waiting for it to return…");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)workspaceDidWake:(NSNotification*)note {
	if (!NSThread.isMainThread) {
		dispatch_async(dispatch_get_main_queue(), ^{
		  [self workspaceDidWake:note];
		});
		return;
	}
	(void)note;
	if (!_timer || (_wakeFreshScan && (_wakeRecoveryPending || _waitingForDriver)))
		return;
	[self beginRecoveryWithHeading:L(@"Restoring Wi-Fi after wake") message:L(@"Checking the adapter state and restarting it safely if needed…")];
	_wakeFreshScan = YES;
	_connect.enabled = NO;
	_refresh.enabled = NO;
	_disconnect.enabled = NO;
	_wakeNextCheckAt = NSProcessInfo.processInfo.systemUptime + 1.0;
	NSLog(@"Ath10kConnectivity: [connection] wake-start");
}
- (void)recoverAfterWake {
	NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
	if (now < _wakeNextCheckAt)
		return;
	if (now > _wakeDeadline) {
		_wakeRecoveryPending = NO;
		_wakeFreshScan = NO;
		_connect.enabled = YES;
		_refresh.enabled = YES;
		_failed = YES;
		_scanInProgress = NO;
		_scanCancelRequested = NO;
		_waitingForInitialScan = NO;
		NSLog(@"Ath10kConnectivity: [connection] recovery-deadline restart-attempts=%lu", (unsigned long)_wakeRestartAttempts);
		_statusHeading.stringValue = L(@"Wi-Fi recovery timed out");
		_status.stringValue = L(@"The adapter did not return after a safe restart. Restart macOS, then try again.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	if (_wakeRestartIssued) {
		kern_return_t result = [self openDriver];
		if (result) {
			_wakeNextCheckAt = now + 1.0;
			return;
		}
		_wakeRecoveryPending = NO;
		_wakeRestartIssued = NO;
		_wakeScanIssued = NO;
		_wakeDisconnectIssued = NO;
		_waitingForDriver = YES;
		_waitingForInitialScan = NO;
		_scanInProgress = NO;
		_scanStartedAt = now;
		_autoConnectAttempted = NO;
		_session = NO;
		_secure = NO;
		_disconnecting = NO;
		_menuShowsConnected = NO;
		_connectedSSID = nil;
		_keysSubmitted = NO;
		_m4Sent = NO;
		_authorized = NO;
		_failed = NO;
		_pendingLength = 0;
		_pendingSSID = nil;
		[self clearPasswordForSave];
		[self clearPendingConnectPassword];
		_supplicant.reset();
		AthSecurity::wipe(_pending, sizeof(_pending));
		[self clearRekeyState];
		[_rows removeAllObjects];
		[_networks removeAllItems];
		_connect.enabled = NO;
		_refresh.enabled = NO;
		_statusHeading.stringValue = L(@"Starting Wi-Fi after wake");
		_status.stringValue = L(@"The adapter is restarting safely. It will scan and reconnect to your preferred saved network when ready.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	if (!_driver) {
		kern_return_t opened = [self openDriver];
		if (opened) {
			_wakeNextCheckAt = now + 1.0;
			return;
		}
	}
	AthControl::Response info{};
	kern_return_t result = [self call:AthControl::Info request:nullptr response:&info];
	if (result) {
		if (result == kIOReturnNotAttached && _driver) {
			IOServiceClose(_driver);
			_driver = 0;
		}
		if (result == kIOReturnNotAttached || result == kIOReturnNotReady) {
			_wakeNextCheckAt = now + 1.0;
			return;
		}
		_wakeNextCheckAt = now + 1.0;
		return;
	}
	if (info.length < 32) {
		_wakeNextCheckAt = now + 1.0;
		return;
	}
	uint32_t state = readLE32(info.data + 28);
	if (state & 1u) {
		_wakeNextCheckAt = now + 1.0;
		return;
	}
	if (state & 2u) {
		_wakeRecoveryPending = NO;
		_failed = YES;
		_scanInProgress = NO;
		_scanCancelRequested = NO;
		_waitingForInitialScan = NO;
		NSLog(@"Ath10kConnectivity: [connection] recovery-quarantine state=0x%x", state);
		_statusHeading.stringValue = L(@"Wi-Fi recovery is blocked");
		_status.stringValue = L(@"The driver reports a DMA safety quarantine. It refused automatic restart; a full system restart may be required.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	if (state & 4u) {
		[self requestSafeAdapterRestartAt:now];
		return;
	}
	AthControl::Response status{};
	result = [self call:AthControl::Status request:nullptr response:&status];
	if (result) {
		_wakeNextCheckAt = now + 1.0;
		return;
	}
	if (!(status.flags & 1u)) {
		// Some wake paths leave the service inactive without setting the explicit
		// restart bit. The driver's Restart operation still performs its guarded
		// quiesce/rematch checks and refuses quarantine or suspended hardware.
		[self requestSafeAdapterRestartAt:now];
		return;
	}
	// A disabled interface or Wi-Fi intent is not a runtime failure. Do not
	// consume wake-scan retries or restart a healthy adapter for that reason.
	if (!(status.flags & 1024u)) {
		_wakeRecoveryPending = NO;
		_wakeFreshScan = NO;
		_wakeScanIssued = NO;
		_wakeDisconnectIssued = NO;
		[self updateWiFiEnabledControl:(status.flags & 1u) != 0];
		_refresh.enabled = YES;
		_connect.enabled = YES;
		_disconnect.enabled = NO;
		_statusHeading.stringValue = L(@"Wi-Fi unavailable");
		_status.stringValue = _wifiEnabledKnown && !_wifiEnabled ? L(@"Turn Wi-Fi on to scan or connect.") : L(@"Enable the macOS network interface before scanning or connecting.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	// The link flag is not evidence of a usable post-sleep association.
	// On a real workspace wake, use a fresh scan even if the old link is up.
	if (_wakeFreshScan) {
		if (status.flags & 64u) {
			_wakeNextCheckAt = now + 1.0;
			return;
		}
		if (!_wakeScanIssued && _wakeDisconnectAttempts < 3 && (status.flags & 4u) && _session && !_manualDisconnect && _connectedSSID.length &&
			AthApp::matchesSavedSecurity([self savedSecurity:_connectedSSID], _connectedSecurity) && (!_secure || [self hasSavedPasswordForSSID:_connectedSSID])) {
			// Only tear down an owned link if credentials are available for a fresh
			// association. The driver's normal Disconnect path owns key/peer cleanup.
			if (!_wakeDisconnectIssued) {
				++_wakeDisconnectAttempts;
				kern_return_t disconnected = [self call:AthControl::Disconnect request:nullptr response:nullptr];
				NSLog(@"Ath10kConnectivity: [connection] wake-disconnect result=0x%x", disconnected);
				if (!disconnected) {
					_wakeDisconnectIssued = YES;
					_menuShowsConnected = NO;
					_disconnect.enabled = NO;
				}
			}
			_wakeNextCheckAt = now + 1.0;
			return;
		}
		if (_wakeDisconnectIssued && status.stage != 0) {
			_wakeNextCheckAt = now + 1.0;
			return;
		}
		if (status.stage == 0 || (status.flags & 4u)) {
			if (status.stage == 0 && (_session || !_wakeScanIssued)) {
				_session = NO;
				_secure = NO;
				_disconnecting = NO;
				_menuShowsConnected = NO;
				_connectedSSID = nil;
				_keysSubmitted = NO;
				_m4Sent = NO;
				_authorized = NO;
				_pendingLength = 0;
				_pendingSSID = nil;
				[self clearPasswordForSave];
				_pendingSwitchSSID = nil;
				[self clearPendingSwitchPassword];
				[self clearPendingConnectPassword];
				_pendingSwitchRow = nil;
				_supplicant.reset();
				AthSecurity::wipe(_pending, sizeof(_pending));
				[self clearRekeyState];
			}
			if (_wakeScanIssued) {
				if (!(status.flags & 2u)) {
					_wakeNextCheckAt = now + 1.0;
					return;
				}
				_wakeScanIssued = NO;
				const bool scanFailed = info.length >= 112 && (readLE32(info.data + 108) & 6u);
				if (((!status.count && !(status.flags & 4u)) || scanFailed) && _wakeScanAttempts < 3) {
					_wakeNextCheckAt = now + 2.0;
					return;
				}
				if (scanFailed) {
					_wakeRecoveryPending = NO;
					_wakeFreshScan = NO;
					_autoConnectAttempted = _manualDisconnect || (status.flags & 4u);
					_refresh.enabled = YES;
					_connect.enabled = YES;
					_disconnect.enabled = _session && (status.flags & 4u);
					_statusHeading.stringValue = L(@"Scan could not start");
					_status.stringValue = L(@"Wake scan failed. Scan again to retry.");
					[self updateMenuProgress:_status.stringValue];
					[self rebuildStatusMenu];
					return;
				}
				_wakeRecoveryPending = NO;
				_wakeFreshScan = NO;
				_autoConnectAttempted = _manualDisconnect || (status.flags & 4u) || !(status.flags & 1024u);
				_connect.enabled = YES;
				_networks.enabled = YES;
				_password.enabled = YES;
				_refresh.enabled = YES;
				_disconnect.enabled = _session && (status.flags & 4u);
				NSLog(@"Ath10kConnectivity: [connection] wake-scan-complete count=%u link=%u", status.count, (status.flags & 4u) != 0 ? 1u : 0u);
				[self loadNetworks];
				return;
			}
			if (!(status.flags & 2u)) {
				_wakeNextCheckAt = now + 1.0;
				return;
			}
			if (_wakeScanAttempts >= 3) {
				_wakeRecoveryPending = NO;
				_wakeFreshScan = NO;
				_autoConnectAttempted = _manualDisconnect || (status.flags & 4u);
				_refresh.enabled = YES;
				_connect.enabled = YES;
				_statusHeading.stringValue = L(@"Scan could not start");
				_status.stringValue = L(@"Wake scan failed. Scan again to retry.");
				[self updateMenuProgress:_status.stringValue];
				[self rebuildStatusMenu];
				return;
			}
			AthControl::Request scan{};
			++_wakeScanAttempts;
			kern_return_t scanned = [self call:AthControl::Scan request:&scan response:nullptr];
			NSLog(@"Ath10kConnectivity: [connection] wake-scan-attempt=%lu result=0x%x", (unsigned long)_wakeScanAttempts, scanned);
			if (!scanned) {
				_wakeScanIssued = YES;
				[_rows removeAllObjects];
				[_networks removeAllItems];
				_copyNetworkDetails.enabled = NO;
			}
			_wakeNextCheckAt = now + (scanned ? 2.0 : 1.0);
			return;
		}
	}
	_wakeRecoveryPending = NO;
	_autoConnectAttempted = _manualDisconnect;
	if (status.flags & 4) {
		_menuShowsConnected = YES;
		_statusHeading.stringValue = L(@"Wi-Fi restored");
		_status.stringValue = L(@"The driver kept the connection through wake.");
		_disconnect.enabled = YES;
	} else if (status.stage != 0) {
		if (!_session) {
			_wakeRecoveryPending = YES;
			[self requestSafeAdapterRestartAt:now];
			return;
		}
		kern_return_t abortResult = [self call:AthControl::Abort request:nullptr response:nullptr];
		if (abortResult) {
			_wakeRecoveryPending = YES;
			[self requestSafeAdapterRestartAt:now];
			return;
		}
		_session = NO;
		_disconnecting = NO;
		_secure = NO;
		_connectedSSID = nil;
		_menuShowsConnected = NO;
		_supplicant.reset();
		AthSecurity::wipe(_pending, sizeof(_pending));
		_pendingLength = 0;
		[self clearRekeyState];
		_wakeRecoveryPending = YES;
		_wakeNextCheckAt = now + 1.0;
		return;
	} else {
		_session = NO;
		_disconnecting = NO;
		_connectedSSID = nil;
		_menuShowsConnected = NO;
		_connect.enabled = YES;
		_networks.enabled = YES;
		_password.enabled = YES;
		_refresh.enabled = YES;
		_statusHeading.stringValue = L(@"Checking saved networks");
		_status.stringValue = L(@"The adapter is ready. Reconnecting to your preferred saved network…");
		[self initialScanOrLoad];
	}
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (NSString*)connectionProgressForStatus:(const AthControl::Response&)status {
	if (status.flags & 32u)
		return L(@"Waiting for the router to retry a WPA2 security message…");
	if (_secure && status.stage > 0 && status.stage < 10) {
		switch (status.stage) {
		case 1:
			return L(@"Starting the connection with the access point…");
		case 2:
			return L(@"Starting the Wi-Fi interface…");
		case 3:
			return L(@"Registering the access point…");
		case 4:
			return L(@"Authenticating with the access point…");
		case 5:
			return L(@"Associating with the network…");
		case 6:
			return L(@"Completing access point setup…");
		case 7:
			return L(@"Authorizing the network link…");
		case 8:
			return L(@"Bringing the network interface up…");
		case 9:
			return L(@"Checking the firmware connection state…");
		}
	}
	if (_secure) {
		if (_rekeyKeysReady || _rekeyResponsePending)
			return L(@"Refreshing WPA2 session keys…");
		if (!_keysSubmitted)
			return L(@"Waiting for the router’s WPA2 handshake…");
		if (!_m4Sent)
			return L(@"Installing WPA2 session keys…");
		if (!_authorized)
			return L(@"Authorizing the secured link…");
		return L(@"Waiting for macOS to bring the network interface up…");
	}
	switch (status.stage) {
	case 1:
		return L(@"Starting the connection with the access point…");
	case 2:
		return L(@"Starting the Wi-Fi interface…");
	case 3:
		return L(@"Registering the access point…");
	case 4:
		return L(@"Authenticating with the access point…");
	case 5:
		return L(@"Associating with the network…");
	case 6:
		return L(@"Completing access point setup…");
	case 7:
		return L(@"Authorizing the network link…");
	case 8:
		return L(@"Bringing the network interface up…");
	case 9:
		return L(@"Checking the firmware connection state…");
	case 10:
		return L(@"Waiting for macOS to configure the network…");
	default:
		return L(@"Waiting for the device and router to finish connecting…");
	}
}
- (void)updateScanSpinner {
	if (!_networkScanSpinner)
		return;
	if (_scanInProgress) {
		_refresh.title = _scanCancelRequested ? L(@"Stopping…") : L(@"Cancel");
		_refresh.enabled = !_scanCancelRequested;
		_networkScanSpinner.hidden = NO;
		[_networkScanSpinner startAnimation:nil];
	} else {
		[_networkScanSpinner stopAnimation:nil];
		_networkScanSpinner.hidden = YES;
	}
}
- (void)resetTrafficRate {
	_trafficRate.reset();
	_lastTrafficSampleAt = 0;
	_trafficRateAvailable = NO;
	_trafficLinkUp = NO;
}
- (void)sampleTrafficRateForStatus:(const AthControl::Response&)status {
	// Driver Status is authoritative, even if App session/menu state lags.
	if (_showTrafficRate.state != NSControlStateValueOn || !_driver || _disconnecting || _wakeRecoveryPending || !(status.flags & 1u) || !(status.flags & 4u) || !(status.flags & 1024u)) {
		[self resetTrafficRate];
		return;
	}
	_trafficLinkUp = YES;
	NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
	if (_lastTrafficSampleAt && now - _lastTrafficSampleAt < 1.0)
		return;
	uint64_t gen = _trafficServiceID, rx = 0;
	unsigned error = 0;
	// Prefer the live counter returned by Info. The registry property is only
	// a compatibility fallback for older kexts and can lag by one maintenance
	// publish (~1 s), which makes a 1 s app sample see stale or doubled deltas.
	AthControl::Response info{};
	const BOOL liveCounter = gen && ![self call:AthControl::Info request:nullptr response:&info] && AthApp::deliveredRxBytes(info, rx);
	if (!liveCounter) {
		// Reacquire the exact opened device by registry ID each fallback sample.
		// No stale service reference is held across stop/rematch, and no other
		// NIC is read.
		io_service_t service = gen ? IOServiceGetMatchingService(kIOMasterPortDefault, IORegistryEntryIDMatching(gen)) : 0;
		if (!service)
			error = 1;
		else {
			uint64_t actual = 0;
			if (IORegistryEntryGetRegistryEntryID(service, &actual) != KERN_SUCCESS || actual != gen)
				error = 2;
			else if (!ReadTrafficCounter(service, CFSTR("Ath10kDataRxBytes"), &rx))
				error = 3;
			IOObjectRelease(service);
		}
	}
	NSTimeInterval sampledAt = NSProcessInfo.processInfo.systemUptime;
	_lastTrafficSampleAt = sampledAt;
	if (error) {
		if (error != _trafficReadError)
			NSLog(@"Ath10kConnectivity: [traffic] counter-read-failed reason=%u", error);
		_trafficReadError = error;
		_trafficRate.reset();
		_trafficRateAvailable = NO;
		return;
	}
	if (_trafficReadError) {
		NSLog(@"Ath10kConnectivity: [traffic] counter-read-recovered");
		_trafficReadError = 0;
	}
	const BOOL wasAvailable = _trafficRateAvailable;
	_trafficRateAvailable = _trafficRate.sample(gen, rx, sampledAt);
	if (_trafficRateAvailable && !wasAvailable)
		NSLog(@"Ath10kConnectivity: [traffic] sample-ready");
}
- (void)toggleTrafficRate:(id)sender {
	(void)sender;
	[NSUserDefaults.standardUserDefaults setBool:(_showTrafficRate.state == NSControlStateValueOn) forKey:kShowTrafficRate];
	[self resetTrafficRate];
	[self updateStatusIcon];
}
- (void)toggleWiFiEnabled:(id)sender {
	// NSSwitch lives inside a custom NSMenuItem view. Close tracking before the
	// menu is rebuilt so its view is never removed during AppKit event dispatch.
	BOOL fromSwitch = [sender isKindOfClass:NSSwitch.class];
	if (fromSwitch)
		[_statusMenu cancelTracking];
	if (_wakeRecoveryPending || _waitingForDriver || !_driver || !_wifiEnabledKnown || !_wifiRuntimeActive) {
		[self updateWiFiEnabledControl:_wifiRuntimeActive];
		return;
	}
	BOOL enabled = fromSwitch ? ((NSSwitch*)sender).state == NSControlStateValueOn : !_wifiEnabled;
	if (enabled == _wifiEnabled) {
		[self updateWiFiEnabledControl:_wifiRuntimeActive];
		return;
	}
	AthControl::Request request{};
	request.index = enabled ? 1u : 0u;
	kern_return_t result = [self call:AthControl::WiFiEnabled request:&request response:nullptr];
	NSLog(@"Ath10kConnectivity: [wifi] enabled-request=%u result=0x%x", enabled ? 1u : 0u, (unsigned)result);
	if (result) {
		_statusHeading.stringValue = L(@"Wi-Fi control failed");
		_status.stringValue = [NSString stringWithFormat:L(@"Could not change the Ath10k Wi-Fi state (0x%x)."), (unsigned)result];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	_wifiEnabled = enabled;
	_wifiEnabledKnown = YES;
	_wifiEnableScanPending = enabled;
	if (!enabled) {
		_wifiEnableScanPending = NO;
		[self resetTrafficRate];
		[_rows removeAllObjects];
		[_networks removeAllItems];
		[_networks addItemWithTitle:L(@"Wi-Fi is Off")];
		_copyNetworkDetails.enabled = NO;
		_disconnect.enabled = NO;
		_connect.enabled = NO;
		_networks.enabled = NO;
		_password.enabled = NO;
		_refresh.enabled = NO;
		_wifiNetworkAvailable = NO;
		_statusHeading.stringValue = L(@"Ath10k Wi-Fi disabled");
		_status.stringValue = L(@"Wi-Fi is off. Turn Wi-Fi on to scan or connect. The macOS network-interface state is unchanged.");
	} else {
		_statusHeading.stringValue = L(@"Ath10k Wi-Fi enabled");
		_status.stringValue = L(@"Wi-Fi is on. The macOS network interface must also be enabled before scanning or connecting.");
	}
	[self updateWiFiEnabledControl:_wifiRuntimeActive];
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}

- (void)updateStatusIcon {
	if (!_statusItem.button)
		return;
	BOOL radioOff = _wifiEnabledKnown && !_wifiEnabled;
	BOOL connected = _wifiEnabled && _session && _menuShowsConnected && !_disconnecting;
	// The signal cycle animation marks an in-flight connection attempt only:
	// scan states render their steady icon so a background sweep never reads
	// as "connecting".
	BOOL animating = _wifiEnabled && !_failed && (_waitingForDriver || (_session && !_disconnecting && !connected));
	BOOL unavailable = _failed || !_driver || !_wifiEnabledKnown || !_wifiRuntimeActive;
	BOOL animateIcon = animating && !unavailable;
	if (animateIcon && !_statusIconAnimating) {
		_statusIconCycle = 0;
		_statusIconAnimating = YES;
	}
	if (!animateIcon)
		_statusIconAnimating = NO;
	NSString* symbol = radioOff ? @"wifi.slash" : (unavailable ? @"wifi.exclamationmark" : @"wifi");
	double value = connected ? SignalStrengthValue(_signalDbm) : 0.0;
	if (animateIcon) {
		switch (_statusIconCycle % 3) {
		case 0:
			value = 0.2;
			break;
		case 1:
			value = 0.5;
			break;
		default:
			value = 1.0;
			break;
		}
	} else if (connected) {
		value = SignalStrengthValue(_signalDbm);
	}
	NSImage* image = WiFiStateImage(symbol, value, 14);
	if (!image)
		image = WiFiStateImage(@"wifi", value, 14);
	// Rate text appears only while connected or scanning; otherwise the icon stands alone.
	BOOL trafficVisible = connected || _scanInProgress || _waitingForInitialScan;
	BOOL show = _showTrafficRate.state == NSControlStateValueOn && _wifiEnabledKnown && _wifiEnabled && trafficVisible;
	// Rendering never invalidates the baseline based on the App's session state.
	// Only the sampler and explicit connection/recovery transitions reset it.
	BOOL valid = _wifiEnabled && _wifiNetworkAvailable && _trafficLinkUp && _trafficRateAvailable && !_failed && !_wakeRecoveryPending && _driver;
	NSString* down = valid ? DownloadRateText(_trafficRate.down) : DownloadRateText(0.0);
	NSStatusBarButton* button = _statusItem.button;
	NSImage* display = show ? TrafficStatusImage(image, down) : image;
	button.title = @"";
	button.imagePosition = NSImageOnly;
	button.imageScaling = NSImageScaleNone;
	// Keep the clickable status-item width equal to the rendered content; do not add horizontal hit-area padding.
	_statusItem.length = show ? display.size.width : NSSquareStatusItemLength;
	button.image = display;
	button.toolTip = show ? [NSString stringWithFormat:L(@"Download: %@"), down] : L(@"Ath10k Wi-Fi");
}
- (void)updateMenuProgress:(NSString*)text {
	(void)text;
	// Connection progress remains available in the settings window/status icon;
	// the status menu intentionally has no standalone "Connected to …" row.
	[self updateStatusIcon];
}
- (void)menuWillOpen:(NSMenu*)menu {
	if (menu != _statusMenu)
		return;
	[self autoScanForPanel];
}
- (NSString*)networkDisplayName:(NSData*)data {
	const uint8_t* b = static_cast<const uint8_t*>(data.bytes);
	AthApp::BSSView view;
	if (!view.parse(b, data.length))
		return L(@"Hidden network");
	NSData* ssid = [self ssidForRow:b];
	NSString* name = SSIDDisplay(ssid) ?: L(@"Hidden network");
	NSUInteger matches = 0;
	for (NSData* row in _rows)
		if ([[self ssidForRow:(const uint8_t*)row.bytes] isEqualToData:ssid])
			++matches;
	if (matches < 2)
		return name;
	// Preserve distinct authentication rows without printing encryption names.
	NSString* suffix = [NSString stringWithFormat:@" · %u / %02X:%02X:%02X", (unsigned)b[40], (unsigned)b[5], (unsigned)b[6], (unsigned)b[7]];
	return [TruncateMenuTextToWidth(name, 110.0) stringByAppendingString:suffix];
}
- (void)rebuildStatusMenu {
	if (!_statusItem)
		return;
	NSMenu* menu = _statusMenu;
	if (!menu) {
		menu = [[NSMenu alloc] initWithTitle:L(@"Ath10k Wi-Fi")];
		_statusMenu = menu;
	}
	// Every interactive menu item is explicitly enabled/disabled by the App;
	// preserve the custom NSSwitch item's state despite its NSMenuItem action=nil.
	menu.autoenablesItems = NO;
	[menu removeAllItems];
	_wifiToggleMenuItem = [[NSMenuItem alloc] initWithTitle:@"" action:nil keyEquivalent:@""];
	_wifiToggleMenuItem.view = [[WiFiToggleMenuRowView alloc] initWithEnabled:_wifiEnabled known:_wifiEnabledKnown controlEnabled:NO target:self action:@selector(toggleWiFiEnabled:) width:kMenuPanelWidth];
	[menu addItem:_wifiToggleMenuItem];
	// Keep the original native separator that sits immediately above Saved Networks.
	// The previous connected-status text row is intentionally removed.
	[menu addItem:NSMenuItem.separatorItem];
	if (_failed) {
		NSMenuItem* retry = [[NSMenuItem alloc] initWithTitle:L(@"Retry Wi-Fi") action:@selector(retryConnection:) keyEquivalent:@""];
		retry.target = self;
		retry.enabled = _driver != 0 && _wifiEnabledKnown && _wifiEnabled;
		[menu addItem:retry];
		[menu addItem:NSMenuItem.separatorItem];
	}
	NSArray<NSData*>* profiles = [self savedNetworks];
	if (_wifiEnabledKnown && _wifiEnabled && _wifiRuntimeActive && _wifiNetworkAvailable) {
		NSMutableArray<NSData*>* savedInRange = [NSMutableArray array];
		for (NSData* ssid in profiles)
			for (NSData* data in _rows)
				if ([[self ssidForRow:(const uint8_t*)data.bytes] isEqualToData:ssid]) {
					[savedInRange addObject:ssid];
					break;
				}
		if (savedInRange.count) {
			NSMenuItem* savedHeading = [[NSMenuItem alloc] initWithTitle:L(@"Saved Networks") action:nil keyEquivalent:@""];
			savedHeading.enabled = NO;
			[menu addItem:savedHeading];
			for (NSData* ssid in savedInRange) {
				const auto security = [self savedSecurity:ssid];
				NSInteger row = [self rowIndexForSSID:ssid security:security];
				BOOL matching = AthApp::usableSecurity(security) && row != NSNotFound;
				BOOL profileConnected = matching && _menuShowsConnected && [_connectedSSID isEqualToData:ssid] && _connectedSecurity == security;
				double signal = 0;
				if (matching) {
					NSData* data = _rows[(NSUInteger)row];
					const uint8_t* b = (const uint8_t*)data.bytes;
					AthApp::BSSView view;
					view.parse(b, data.length);
					signal = SignalStrengthValue((int32_t)view.snr - 95);
				}
				NSString* profileTitle = matching ? [self networkDisplayName:_rows[(NSUInteger)row]] : SSIDDisplay(ssid);
				NSMenuItem* profile = [[NSMenuItem alloc] initWithTitle:TruncateMenuText(profileTitle) action:nil keyEquivalent:@""];
				profile.view = [[WiFiMenuRowView alloc] initWithName:TruncateMenuTextToWidth(profileTitle, 220.0) signal:signal connected:profileConnected accessory:1 width:kMenuPanelWidth];
				NSMenu* actions = [[NSMenu alloc] initWithTitle:SSIDDisplay(ssid)];
				NSMenuItem* connect = [[NSMenuItem alloc] initWithTitle:L(@"Connect") action:@selector(connectSavedNetwork:) keyEquivalent:@""];
				connect.target = self;
				connect.representedObject = @{@"ssid" : ssid, @"security" : @((NSUInteger)security)};
				connect.enabled = matching;
				[actions addItem:connect];
				NSMenuItem* preferred = [[NSMenuItem alloc] initWithTitle:L(@"Make Preferred") action:@selector(makePreferredNetwork:) keyEquivalent:@""];
				preferred.target = self;
				preferred.representedObject = ssid;
				preferred.state = [profiles.firstObject isEqualToData:ssid] ? NSControlStateValueOn : NSControlStateValueOff;
				[actions addItem:preferred];
				[actions addItem:NSMenuItem.separatorItem];
				NSMenuItem* forget = [[NSMenuItem alloc] initWithTitle:L(@"Forget Network") action:@selector(forgetNetworkFromMenu:) keyEquivalent:@""];
				forget.target = self;
				forget.representedObject = ssid;
				[actions addItem:forget];
				profile.submenu = actions;
				[menu addItem:profile];
			}
			[menu addItem:NSMenuItem.separatorItem];
		}
		NSMenuItem* section = [NSMenuItem new];
		section.enabled = NO;
		NSView* headingView = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kMenuPanelWidth, 20)];
		headingView.autoresizingMask = NSViewWidthSizable;
		NSTextField* headingLabel = [NSTextField labelWithString:L(@"Nearby Networks")];
		headingLabel.font = [NSFont menuFontOfSize:0];
		headingLabel.textColor = NSColor.disabledControlTextColor;
		[headingLabel sizeToFit];
		headingLabel.frame = NSMakeRect(kNearbyNetworksHeadingFrameInset, 2, headingLabel.frame.size.width, 16);
		[headingView addSubview:headingLabel];
		NSProgressIndicator* spinner = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(kMenuPanelWidth - 28, 3, 14, 14)];
		spinner.style = NSProgressIndicatorStyleSpinning;
		spinner.controlSize = NSControlSizeSmall;
		spinner.autoresizingMask = NSViewMinXMargin;
		spinner.usesThreadedAnimation = YES;
		spinner.displayedWhenStopped = NO;
		spinner.alphaValue = 0.5;
		spinner.hidden = !_scanInProgress;
		if (_scanInProgress)
			[spinner startAnimation:nil];
		[headingView addSubview:spinner];
		section.view = headingView;
		[menu addItem:section];
		if (!_rows.count) {
			NSMenuItem* empty = [[NSMenuItem alloc] initWithTitle:L(@"Scan to find networks") action:nil keyEquivalent:@""];
			empty.enabled = NO;
			[menu addItem:empty];
		}
		BOOL addedNearby = NO;
		NSUInteger nearbyCount = 0;
		for (NSUInteger i = 0; i < _rows.count && nearbyCount < 10; ++i) {
			const uint8_t* b = static_cast<const uint8_t*>(_rows[i].bytes);
			NSData* ssid = [self ssidForRow:b];
			const auto security = AthApp::networkSecurity(b, _rows[i].length);
			if (ssid && [profiles containsObject:ssid] && AthApp::matchesSavedSecurity([self savedSecurity:ssid], security))
				continue;
			NSString* title = [self networkDisplayName:_rows[i]];
			NSString* displayTitle = TruncateMenuTextToWidth(title, 220.0);
			BOOL checked = _menuShowsConnected && [_connectedSSID isEqualToData:ssid] && _connectedSecurity == security;
			AthApp::BSSView view;
			view.parse(b, _rows[i].length);
			uint32_t snr = view.snr;
			double signal = SignalStrengthValue((int32_t)snr - 95);
			NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:displayTitle action:@selector(selectNetworkFromMenu:) keyEquivalent:@""];
			item.view = [[WiFiMenuRowView alloc] initWithName:displayTitle signal:signal connected:checked accessory:(b[1] ? 2 : 0)width:kMenuPanelWidth];
			item.target = self;
			item.representedObject = _rows[i];
			item.enabled = AthApp::usableSecurity(security);
			[menu addItem:item];
			addedNearby = YES;
			++nearbyCount;
		}
		if (_rows.count && !addedNearby) {
			NSMenuItem* empty = [[NSMenuItem alloc] initWithTitle:L(@"No other networks nearby") action:nil keyEquivalent:@""];
			empty.enabled = NO;
			[menu addItem:empty];
		}
	} else {
		NSString* notice = !_wifiEnabledKnown || !_wifiRuntimeActive ? L(@"Wi-Fi control unavailable") : (!_wifiEnabled ? L(@"Wi-Fi is Off") : L(@"Enable the macOS network interface before scanning or connecting."));
		NSMenuItem* unavailable = [[NSMenuItem alloc] initWithTitle:notice action:nil keyEquivalent:@""];
		unavailable.enabled = NO;
		[menu addItem:unavailable];
	}
	[menu addItem:NSMenuItem.separatorItem];
	NSMenuItem* open = [[NSMenuItem alloc] initWithTitle:L(@"Wi-Fi Settings") action:@selector(showWindow:) keyEquivalent:@""];
	open.target = self;
	open.view = [[MenuTextRowView alloc] initWithTitle:L(@"Wi-Fi Settings") width:kMenuPanelWidth];
	[menu addItem:open];
	[menu addItem:NSMenuItem.separatorItem];
	NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:L(@"Quit Ath10k Connectivity") action:@selector(terminate:) keyEquivalent:@""];
	quit.target = NSApp;
	[menu addItem:quit];
	for (NSMenuItem* item in menu.itemArray)
		if (item.submenu)
			item.submenu.minimumWidth = kMenuPanelWidth;
	menu.minimumWidth = kMenuPanelWidth;
	menu.delegate = self;
	_statusMenu = menu;
	_statusItem.menu = menu;
	[self updateStatusIcon];
}
- (void)connectSavedNetwork:(NSMenuItem*)sender {
	NSDictionary* profile = sender.representedObject;
	if (![profile isKindOfClass:NSDictionary.class])
		return;
	profile = [profile copy];
	[self runAfterMenuTracking:^{
		[self connectSavedProfile:profile];
	}];
}
- (void)connectSavedProfile:(NSDictionary*)profile {
	NSData* ssid = SSIDFromProfile(profile[@"ssid"]);
	if (!ssid.length)
		return;
	const auto security = [self savedSecurity:ssid];
	if (!AthApp::usableSecurity(security) || [profile[@"security"] unsignedIntegerValue] != (NSUInteger)security)
		return;
	NSInteger index = [self rowIndexForSSID:ssid security:security];
	if (index == NSNotFound)
		return;
	if (![self selectNetworkForSSID:ssid security:security])
		return;
	[self resetPasswordControlsForRow:_networks.selectedItem.representedObject];
	[self connect:profile];
}
- (void)makePreferredNetwork:(NSMenuItem*)sender {
	NSData* ssid = SSIDFromProfile(sender.representedObject);
	NSMutableArray<NSData*>* profiles = [[self savedNetworks] mutableCopy];
	if (!ssid || ![profiles containsObject:ssid])
		return;
	[profiles removeObject:ssid];
	[profiles insertObject:ssid atIndex:0];
	[self storeSavedNetworks:profiles];
	_switchPreferredSSID = nil;
	_switchPreferredUntil = nil;
	[self rebuildStatusMenu];
}
- (void)forgetNetworkFromMenu:(NSMenuItem*)sender {
	NSData* ssid = sender.representedObject;
	if (![ssid isKindOfClass:NSData.class])
		return;
	ssid = [ssid copy];
	[self runAfterMenuTracking:^{
		[self forgetSSID:ssid];
	}];
}
- (void)retryConnection:(NSMenuItem*)sender {
	(void)sender;
	if (!_driver || !_failed)
		return;
	_autoRecoveryGenerations = 0;
	_supplicant.reset();
	AthSecurity::wipe(_pending, sizeof(_pending));
	[self clearRekeyState];
	_pendingLength = 0;
	[self beginRecoveryWithHeading:L(@"Retrying Wi-Fi") message:L(@"Checking the driver state and restarting the adapter safely if needed…")];
}
- (void)toggleLaunchAtLogin:(id)sender {
	(void)sender;
	if (@available(macOS 13.0, *)) {
		NSError* error = nil;
		BOOL enabled = SMAppService.mainAppService.status == SMAppServiceStatusEnabled;
		BOOL ok = enabled ? [SMAppService.mainAppService unregisterAndReturnError:&error] : [SMAppService.mainAppService registerAndReturnError:&error];
		if (!ok) {
			_statusHeading.stringValue = L(@"Launch at Login unchanged");
			_status.stringValue = error.localizedDescription ?: L(@"macOS could not update the login item.");
		} else {
			_statusHeading.stringValue = enabled ? L(@"Launch at Login off") : L(@"Launch at Login on");
			_status.stringValue = enabled ? L(@"Ath10k Connectivity will no longer open automatically when you sign in.") : L(@"Ath10k Connectivity will start in the menu bar when you sign in. The window stays hidden.");
		}
		_launchAtLogin.state = SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
	} else {
		_statusHeading.stringValue = L(@"Not available");
		_status.stringValue = L(@"Automatic launch requires macOS 13 or later.");
	}
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
// 菜单 action 同步访问钥匙串时，NSMenu 仍处于 tracking，系统钥匙串授权框
// 会被压在菜单后面拿不到键盘焦点（密码框无法输入）。把动作推迟到菜单关闭
// 后的主队列，并先激活本 App，让系统对话框成为前台窗口。
- (void)runAfterMenuTracking:(dispatch_block_t)action {
	if (!action)
		return;
	dispatch_async(dispatch_get_main_queue(), ^{
		[NSApp activateIgnoringOtherApps:YES];
		action();
	});
}
- (void)selectNetworkFromMenu:(NSMenuItem*)sender {
	NSData* value = sender.representedObject;
	if (![value isKindOfClass:NSData.class] || value.length < 44)
		return;
	NSData* data = [value copy];
	[self runAfterMenuTracking:^{
		[self selectNetworkFromMenuData:data];
	}];
}
- (void)selectNetworkFromMenuData:(NSData*)data {
	if ([_rows indexOfObjectIdenticalTo:data] == NSNotFound) {
		// The menu-open auto scan can finish while the status menu is still
		// tracked; loadNetworks then replaces the row objects and the visible
		// rows keep pointing at the stale instances. Re-resolve the clicked
		// row by SSID and security against the current list instead of
		// silently dropping the click; only a network that left the fresh
		// scan stays unclickable.
		NSData* ssid = [self ssidForRow:(const uint8_t*)data.bytes];
		const auto security = AthApp::networkSecurity((const uint8_t*)data.bytes, data.length);
		const NSInteger row = [self rowIndexForSSID:ssid security:security];
		if (row == NSNotFound)
			return;
		data = _rows[(NSUInteger)row];
	}
	[self selectNetworkData:data];
	if (_networks.selectedItem.representedObject != data)
		return;
	const uint8_t* b = (const uint8_t*)data.bytes;
	[self resetPasswordControlsForRow:data];
	if (b[1]) {
		NSData* ssid = [self ssidForRow:b];
		if (ssid && [self hasSavedPasswordForSSID:ssid]) {
			[self connect:data];
		} else {
			[self showWindow:nil];
			[_window makeFirstResponder:_password];
			_statusHeading.stringValue = L(@"Password needed");
			_status.stringValue = L(@"Enter the password for this WPA2 network, then click Connect.");
		}
	} else
		[self connect:nil];
}
- (void)showWindow:(id)sender {
	(void)sender;
	// A user-acted open (status button) supersedes the prompt attribution so
	// manually opened panels are never closed by the connect flow.
	if (sender)
		_promptPanelOpen = NO;
	[_window makeKeyAndOrderFront:nil];
	[NSApp activateIgnoringOtherApps:YES];
}
- (void)copySelectedNetworkDetails:(id)sender {
	(void)sender;
	NSData* data = _networks.selectedItem.representedObject;
	if (![data isKindOfClass:NSData.class] || data.length < 44 || [_rows indexOfObjectIdenticalTo:data] == NSNotFound)
		return;
	const uint8_t* b = static_cast<const uint8_t*>(data.bytes);
	AthApp::BSSView view;
	if (!view.parse(b, data.length))
		return;
	uint16_t rsnLength = view.rsnLength;
	NSMutableString* rsn = [NSMutableString stringWithCapacity:rsnLength * 2];
	for (NSUInteger i = 0; i < rsnLength; ++i)
		[rsn appendFormat:@"%02x", b[44 + i]];
	NSString* ssid = SSIDDisplay([self ssidForRow:b]) ?: L(@"Hidden or binary SSID");
	NSString* bssid = [NSString stringWithFormat:@"%02x:%02x:%02x:%02x:%02x:%02x", (unsigned)b[2], (unsigned)b[3], (unsigned)b[4], (unsigned)b[5], (unsigned)b[6], (unsigned)b[7]];
	NSString* security =
		b[1] ? (b[41] ? [NSString stringWithFormat:L(@"driver accepts %@"), [self securityForRow:b length:data.length]] : L(@"driver rejects this protected network")) : L(@"open network");
	NSString* details = [NSString stringWithFormat:L(@"Ath10k selected-network security details\nSSID: %@\nBSSID: %@\nChannel: %u\nPrivacy: %@\nDriver classification: %@\nRSN IE length: %u\nRSN IE (hex): %@\n\nThis report contains no Wi-Fi password."),
												   ssid, bssid, (unsigned)b[40], b[1] ? L(@"protected") : L(@"open"), security, (unsigned)rsnLength, rsnLength ? rsn : L(@"(none)")];
	NSPasteboard* pasteboard = NSPasteboard.generalPasteboard;
	[pasteboard clearContents];
	[pasteboard setString:details forType:NSPasteboardTypeString];
	_statusHeading.stringValue = L(@"Network details copied");
	_status.stringValue = L(@"Paste the copied report here so I can identify which advertised security field is rejected. You may redact the BSSID.");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)saveSuccessfulConnection {
	if (_didSaveCredentials)
		return;
	_didSaveCredentials = YES;
	if (!_pendingSSID.length) {
		_statusHeading.stringValue = L(@"Connected");
		_status.stringValue = L(@"The link is up. macOS is requesting network settings; keep this app open while you use the connection.");
		[self clearPasswordForSave];
		_pendingSSID = nil;
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (_secure && !_passwordForSave.length) {
		_statusHeading.stringValue = L(@"Connected");
		_status.stringValue = L(@"Connected, but the password could not be saved. You can enter it next time.");
		[self clearPasswordForSave];
		_pendingSSID = nil;
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (_secure && ![self savePassword:_passwordForSave forSSID:_pendingSSID]) {
		_statusHeading.stringValue = L(@"Connected");
		_status.stringValue = L(@"Connected, but Keychain could not save the password. You can enter it next time.");
		[self clearPasswordForSave];
		_pendingSSID = nil;
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	[self prioritizeSSID:_pendingSSID security:_connectedSecurity];
	_statusHeading.stringValue = L(@"Connected");
	_status.stringValue = L(@"The link is up. macOS is requesting network settings; keep this app open while you use the connection.");
	[self resetPasswordControlsForRow:_networks.selectedItem.representedObject];
	[self rebuildStatusMenu];
	[self clearPasswordForSave];
	_pendingSSID = nil;
}
- (void)applicationDidFinishLaunching:(NSNotification*)note {
	(void)note;
	_rows = [NSMutableArray array];
	_signalDbm = INT32_MIN;
	_wifiEnabled = YES;
	_wifiNetworkAvailable = NO;
	NSLog(@"Ath10kConnectivity: [connection] app-version=%@", NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] ?: @"unknown");
	NSFont* titleFont = [NSFont boldSystemFontOfSize:22];
	NSFont* subtitleFont = [NSFont systemFontOfSize:kTextFontSize];
	NSFont* footFont = [NSFont systemFontOfSize:kTextFontSize];
	NSString* titleText = L(@"Connect to a network");
	NSString* subtitleText = L(@"Experimental support for open networks and WPA2-Personal with AES pairwise; TKIP group keys are supported.");
	NSString* footText = L(@"Keep this app open while connected. Supports WPA2-PSK with AES/CCMP pairwise and AES or TKIP group keys, including group and pairwise key renewal. WPA3, required PMF, TKIP pairwise, enterprise, and hidden-SSID networks are not supported.");
	const CGFloat cardHeadingFontSize = 14.0;
	NSFont* cardHeadingFont = [NSFont boldSystemFontOfSize:cardHeadingFontSize];
	const CGFloat cardHeadingHeight = NormalizedTextLineHeight(cardHeadingFont);
	const CGFloat cardTopInset = 14.0;
	const CGFloat networkHeight = 158.0;
	const CGFloat statusHeight = 116.0;
	const CGFloat launchHeight = 22.0;
	const CGFloat trafficHeight = 22.0;
	const CGFloat contentWidth = kSettingPanelWidth - 2 * kPadding;
	const CGFloat cardWidth = contentWidth;
	const CGFloat innerX = 2 * kPadding;
	const CGFloat innerWidth = cardWidth - 2 * kPadding;
	CGFloat actionWidth = innerWidth * 0.25;
	if (actionWidth < 72.0)
		actionWidth = 72.0;
	const CGFloat fieldWidth = innerWidth - kPadding / 2 - actionWidth;
	const CGFloat actionX = innerX + innerWidth - actionWidth;
	const CGFloat statusButtonWidth = (innerWidth - kPadding / 2) / 2.0;
	CGFloat titleHeight = TextHeight(titleText, titleFont, contentWidth);
	CGFloat subtitleHeight = TextHeight(subtitleText, subtitleFont, contentWidth - 4.0);
	CGFloat footHeight = TextHeight(footText, footFont, contentWidth);
	CGFloat contentHeight = kPadding + footHeight + 10.0 + launchHeight + trafficHeight + 10.0 + statusHeight + 10.0 + networkHeight + 10.0 + subtitleHeight + 6.0 + titleHeight + kWindowTopInset;
	// Width is fixed; height follows the measured title/subtitle/footer layout.
	NSRect contentRect = NSMakeRect(0, 0, kSettingPanelWidth, contentHeight);
	NSWindowStyleMask windowMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
	_window = [[NSWindow alloc] initWithContentRect:contentRect styleMask:windowMask backing:NSBackingStoreBuffered defer:NO];
	[_window setReleasedWhenClosed:NO];
	_window.delegate = self;
	[_window setContentMinSize:NSMakeSize(kSettingPanelWidth, contentHeight)];
	[_window setContentMaxSize:NSMakeSize(kSettingPanelWidth, contentHeight)];
	NSString* version = NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] ?: @"";
	_window.title = [NSString stringWithFormat:L(@"Wi-Fi Settings"), version];
	[_window center];
	NSView* v = _window.contentView;
	CGFloat footerY = kPadding;
	CGFloat launchY = footerY + footHeight + 10.0;
	CGFloat trafficY = launchY + launchHeight;
	CGFloat statusY = trafficY + trafficHeight + 10.0;
	CGFloat networkY = statusY + statusHeight + 10.0;
	CGFloat subtitleY = networkY + networkHeight + 10.0;
	CGFloat titleY = subtitleY + subtitleHeight + 6.0;
	LineHeightTextField* title = [LineHeightTextField wrappingLabelWithString:titleText];
	title.font = titleFont;
	title.lineBreakMode = NSLineBreakByWordWrapping;
	title.maximumNumberOfLines = 2;
	title.preferredMaxLayoutWidth = contentWidth;
	title.normalizedLineHeight = NormalizedTextLineHeight(titleFont);
	title.frame = NSMakeRect(kPadding, titleY, contentWidth, titleHeight);
	[v addSubview:title];
	LineHeightTextField* subtitle = [LineHeightTextField wrappingLabelWithString:subtitleText];
	subtitle.font = subtitleFont;
	subtitle.textColor = NSColor.secondaryLabelColor;
	subtitle.lineBreakMode = NSLineBreakByWordWrapping;
	subtitle.maximumNumberOfLines = 6;
	subtitle.preferredMaxLayoutWidth = contentWidth - 4.0;
	subtitle.normalizedLineHeight = NormalizedTextLineHeight(subtitleFont);
	subtitle.frame = NSMakeRect(kPadding + 2.0, subtitleY, contentWidth - 4.0, subtitleHeight);
	[v addSubview:subtitle];

	NSBox* networkCard = [[NSBox alloc] initWithFrame:NSMakeRect(kPadding, networkY, cardWidth, networkHeight)];
	networkCard.boxType = NSBoxCustom;
	networkCard.borderType = NSLineBorder;
	networkCard.borderWidth = 1;
	networkCard.cornerRadius = 10;
	networkCard.borderColor = NSColor.separatorColor;
	networkCard.fillColor = NSColor.controlBackgroundColor;
	[v addSubview:networkCard];
	LineHeightTextField* networkHeading = [LineHeightTextField labelWithString:L(@"Network")];
	networkHeading.font = cardHeadingFont;
	[networkHeading sizeToFit];
	networkHeading.normalizedLineHeight = cardHeadingHeight;
	networkHeading.frame = NSMakeRect(innerX, networkY + networkHeight - cardTopInset - cardHeadingHeight, networkHeading.frame.size.width, cardHeadingHeight);
	[v addSubview:networkHeading];
	_networkScanSpinner = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(innerX + innerWidth - 14, networkY + 126, 14, 14)];
	_networkScanSpinner.style = NSProgressIndicatorStyleSpinning;
	_networkScanSpinner.controlSize = NSControlSizeSmall;
	_networkScanSpinner.usesThreadedAnimation = YES;
	_networkScanSpinner.displayedWhenStopped = NO;
	_networkScanSpinner.alphaValue = 0.5;
	_networkScanSpinner.hidden = YES;
	[v addSubview:_networkScanSpinner];
	LineHeightTextField* networkHint = [LineHeightTextField labelWithString:L(@"Choose a nearby network, then enter its password if required.")];
	networkHint.font = [NSFont systemFontOfSize:kTextFontSize];
	networkHint.textColor = NSColor.secondaryLabelColor;
	networkHint.lineBreakMode = NSLineBreakByTruncatingTail;
	networkHint.maximumNumberOfLines = 1;
	networkHint.normalizedLineHeight = NormalizedTextLineHeight(networkHint.font);
	networkHint.frame = NSMakeRect(innerX, networkY + 100, innerWidth, networkHint.normalizedLineHeight);
	[v addSubview:networkHint];
	_networks = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(innerX, networkY + 66, fieldWidth, 30) pullsDown:NO];
	[_networks addItemWithTitle:L(@"Choose a network…")];
	_networks.menu.minimumWidth = _networks.frame.size.width;
	((NSPopUpButtonCell*)_networks.cell).altersStateOfSelectedItem = NO;
	_networks.target = self;
	_networks.action = @selector(networkSelectionChanged:);
	[v addSubview:_networks];
	_refresh = [NSButton buttonWithTitle:L(@"Scan") target:self action:@selector(refresh:)];
	_refresh.frame = NSMakeRect(actionX, networkY + 66, actionWidth, 30);
	[v addSubview:_refresh];
	LineHeightTextField* passwordLabel = [LineHeightTextField labelWithString:L(@"Password")];
	passwordLabel.font = [NSFont systemFontOfSize:kTextFontSize];
	passwordLabel.textColor = NSColor.secondaryLabelColor;
	passwordLabel.normalizedLineHeight = NormalizedTextLineHeight(passwordLabel.font);
	passwordLabel.frame = NSMakeRect(innerX, networkY + 47, innerWidth, passwordLabel.normalizedLineHeight);
	[v addSubview:passwordLabel];
	_password = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(innerX, networkY + 17, fieldWidth, 24)];
	_password.bezeled = YES;
	_password.bezelStyle = NSTextFieldRoundedBezel;
	_password.drawsBackground = YES;
	_password.font = [NSFont systemFontOfSize:13];
	_password.maximumNumberOfLines = 1;
	_password.cell.wraps = NO;
	_password.cell.usesSingleLineMode = YES;
	_password.cell.scrollable = YES;
	_password.cell.lineBreakMode = NSLineBreakByClipping;
	_password.placeholderString = L(@"WPA2 password (8–63 bytes)");
	_password.delegate = self;
	[v addSubview:_password];
	_connect = [NSButton buttonWithTitle:L(@"Connect") target:self action:@selector(connect:)];
	_connect.frame = NSMakeRect(actionX, networkY + 14, actionWidth, 30);
	[v addSubview:_connect];

	_launchAtLogin = [NSButton checkboxWithTitle:L(@"Launch at Login") target:self action:@selector(toggleLaunchAtLogin:)];
	_launchAtLogin.font = [NSFont systemFontOfSize:kTextFontSize];
	_launchAtLogin.frame = NSMakeRect(kPadding, launchY, contentWidth, launchHeight);
	_launchAtLogin.cell.lineBreakMode = NSLineBreakByTruncatingTail;
	if (@available(macOS 13.0, *))
		_launchAtLogin.state = [SMAppService.mainAppService status] == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
	else {
		_launchAtLogin.title = L(@"Launch at Login (macOS 13+)");
		_launchAtLogin.enabled = NO;
	}
	[v addSubview:_launchAtLogin];
	_showTrafficRate = [NSButton checkboxWithTitle:L(@"Show Wi-Fi download speed in menu bar") target:self action:@selector(toggleTrafficRate:)];
	_showTrafficRate.font = [NSFont systemFontOfSize:kTextFontSize];
	_showTrafficRate.frame = NSMakeRect(kPadding, trafficY, contentWidth, trafficHeight);
	_showTrafficRate.state = [NSUserDefaults.standardUserDefaults boolForKey:kShowTrafficRate] ? NSControlStateValueOn : NSControlStateValueOff;
	[v addSubview:_showTrafficRate];
	NSBox* statusCard = [[NSBox alloc] initWithFrame:NSMakeRect(kPadding, statusY, cardWidth, statusHeight)];
	statusCard.boxType = NSBoxCustom;
	statusCard.borderType = NSLineBorder;
	statusCard.borderWidth = 1;
	statusCard.cornerRadius = 10;
	statusCard.borderColor = NSColor.separatorColor;
	statusCard.fillColor = NSColor.controlBackgroundColor;
	[v addSubview:statusCard];
	LineHeightTextField* statusHeading = [LineHeightTextField labelWithString:L(@"Status")];
	_statusHeading = statusHeading;
	statusHeading.font = cardHeadingFont;
	statusHeading.lineBreakMode = NSLineBreakByTruncatingTail;
	statusHeading.maximumNumberOfLines = 1;
	statusHeading.normalizedLineHeight = cardHeadingHeight;
	statusHeading.frame = NSMakeRect(innerX, statusY + statusHeight - cardTopInset - cardHeadingHeight, innerWidth, cardHeadingHeight);
	[v addSubview:statusHeading];
	LineHeightTextField* statusText = [LineHeightTextField wrappingLabelWithString:L(@"Looking for the Ath10kMac driver…")];
	_status = statusText;
	statusText.font = [NSFont systemFontOfSize:kTextFontSize];
	statusText.textColor = NSColor.secondaryLabelColor;
	statusText.lineBreakMode = NSLineBreakByWordWrapping;
	statusText.maximumNumberOfLines = 2;
	statusText.preferredMaxLayoutWidth = innerWidth;
	const CGFloat statusLineHeight = NormalizedTextLineHeight(statusText.font);
	statusText.normalizedLineHeight = statusLineHeight;
	statusText.frame = NSMakeRect(innerX, statusY + 44, innerWidth, 2.0 * statusLineHeight);
	[v addSubview:statusText];
	_copyNetworkDetails = [NSButton buttonWithTitle:L(@"Copy network details") target:self action:@selector(copySelectedNetworkDetails:)];
	_copyNetworkDetails.frame = NSMakeRect(innerX, statusY + 10, statusButtonWidth, 28);
	_copyNetworkDetails.cell.lineBreakMode = NSLineBreakByTruncatingTail;
	_copyNetworkDetails.enabled = NO;
	[v addSubview:_copyNetworkDetails];
	_disconnect = [NSButton buttonWithTitle:L(@"Disconnect") target:self action:@selector(disconnect:)];
	_disconnect.frame = NSMakeRect(innerX + statusButtonWidth + kPadding / 2, statusY + 10, statusButtonWidth, 28);
	_disconnect.cell.lineBreakMode = NSLineBreakByTruncatingTail;
	_disconnect.enabled = NO;
	[v addSubview:_disconnect];
	LineHeightTextField* foot = [LineHeightTextField wrappingLabelWithString:footText];
	foot.font = footFont;
	foot.textColor = NSColor.tertiaryLabelColor;
	foot.lineBreakMode = NSLineBreakByWordWrapping;
	foot.maximumNumberOfLines = 8;
	foot.preferredMaxLayoutWidth = contentWidth;
	foot.normalizedLineHeight = NormalizedTextLineHeight(footFont);
	foot.frame = NSMakeRect(kPadding, footerY, contentWidth, footHeight);
	[v addSubview:foot];
	_statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
	NSImage* wifiIcon = [NSImage imageWithSystemSymbolName:@"wifi" accessibilityDescription:nil];
	if (wifiIcon) {
		[wifiIcon setTemplate:YES];
		_statusItem.button.image = wifiIcon;
	} else
		_statusItem.button.title = L(@"Wi-Fi");
	[self rebuildStatusMenu];
	[[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self selector:@selector(workspaceDidWake:) name:NSWorkspaceDidWakeNotification object:nil];
	kern_return_t r = [self openDriver];
	if (r == kIOReturnNotFound) {
		_statusHeading.stringValue = L(@"Driver not found");
		_status.stringValue = L(@"Ath10kMac was not found. Check that the driver is loaded, then reopen this app.");
		_connect.enabled = NO;
		_refresh.enabled = NO;
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (r) {
		_statusHeading.stringValue = L(@"Driver unavailable");
		_status.stringValue = [NSString stringWithFormat:L(@"Could not open the driver (0x%x). Check its version and permissions."), r];
		_connect.enabled = NO;
		_refresh.enabled = NO;
		return;
	}
	[self updateWiFiEnabledControl:NO];
	_waitingForDriver = YES;
	_scanStartedAt = NSProcessInfo.processInfo.systemUptime;
	_refresh.enabled = NO;
	_refresh.title = L(@"Starting…");
	_statusHeading.stringValue = L(@"Starting Wi-Fi driver");
	_status.stringValue = L(@"macOS can finish starting while Ath10kMac initializes the adapter. Wi-Fi will appear when initialization completes.");
	[self rebuildStatusMenu];
	_timer = [NSTimer timerWithTimeInterval:0.5 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
	[[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
}
- (void)initialScanOrLoad {
	AthControl::Response st{};
	kern_return_t result = [self call:AthControl::Status request:nullptr response:&st];
	if (result) {
		[self refresh:nil];
		return;
	}
	if (st.flags & 2) {
		_waitingForInitialScan = NO;
		if (st.count) {
			[self loadNetworks];
			return;
		}
		[self refresh:nil];
		return;
	}
	_waitingForInitialScan = YES;
	_scanStartedAt = NSProcessInfo.processInfo.systemUptime;
	_refresh.enabled = NO;
	_refresh.title = L(@"Waiting…");
	_statusHeading.stringValue = L(@"Preparing scan");
	_status.stringValue = L(@"Waiting for the driver's first fast scan to finish…");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)refresh:(id)sender {
	(void)sender;
	if (!_driver || _wakeRecoveryPending)
		return;
	if (_scanInProgress) {
		if (_scanCancelRequested)
			return;
		AthControl::Request stop{};
		stop.index = 1;
		kern_return_t result = [self call:AthControl::Scan request:&stop response:nullptr];
		NSLog(@"Ath10kConnectivity: [scan] cancel-request result=0x%x", (unsigned)result);
		if (result) {
			_status.stringValue = [NSString stringWithFormat:L(@"Could not cancel scan (0x%x). Wait for it to finish."), (unsigned)result];
		} else {
			_scanCancelRequested = YES;
			_status.stringValue = L(@"Waiting for the driver to finish cancelling the scan…");
		}
		[self updateScanSpinner];
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	AthControl::Response st{};
	if ([self call:AthControl::Status request:nullptr response:&st])
		return;
	if (!(st.flags & 1024u)) {
		_statusHeading.stringValue = L(@"Wi-Fi unavailable");
		_status.stringValue = L(@"Enable Wi-Fi and the network interface before scanning or connecting.");
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (!(st.flags & 2)) {
		_waitingForInitialScan = YES;
		_scanStartedAt = NSProcessInfo.processInfo.systemUptime;
		_refresh.enabled = NO;
		_refresh.title = L(@"Waiting…");
		_statusHeading.stringValue = L(@"Preparing scan");
		_status.stringValue = L(@"Waiting for the driver's first scan to finish…");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	AthControl::Request scan{};
	// Firmware scans hop back to the home channel between dwell periods, so a
	// live link stays associated. Keep connected scans on the fast plan
	// (non-DFS channels, short dwell) so the AP never sees a long absence.
	scan.index = (st.flags & 4u) ? 2 : 0;
	kern_return_t result = [self call:AthControl::Scan request:&scan response:nullptr];
	if (result) {
		_statusHeading.stringValue = L(@"Scan could not start");
		_status.stringValue = [NSString stringWithFormat:L(@"The driver could not start a scan (0x%x). Wait a moment and try again."), result];
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	_scanCancelRequested = NO;
	_scanInProgress = YES;
	_scanStartedAt = NSProcessInfo.processInfo.systemUptime;
	_lastPanelScanAt = _scanStartedAt;
	// Progressive refreshes fire only when the sweep grows the cache past the
	// pre-scan count; the stale live cache must not re-render every tick.
	_lastScanResultCount = st.count;
	// Keep the cached list visible while scanning: beacons merge into the
	// driver's live cache progressively and the finished sweep replaces the
	// list wholesale, so the user never sees the networks blank out.
	_refresh.title = L(@"Scan");
	[self updateScanSpinner];
	[self rebuildStatusMenu];
}
- (void)autoScanForPanel {
	if (!_driver || !_wifiEnabledKnown || !_wifiEnabled || !_wifiRuntimeActive || _scanInProgress || _panelScanRetryAt || _waitingForDriver || _waitingForInitialScan || _wakeRecoveryPending ||
		_disconnecting)
		return;
	NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
	if (_lastPanelScanAt && now - _lastPanelScanAt < 2.0)
		return;
	AthControl::Response status{};
	if ([self call:AthControl::Status request:nullptr response:&status] || !(status.flags & 2) || !(status.flags & 1024u))
		return;
	AthControl::Request scan{};
	scan.index = (_session && _menuShowsConnected && !_disconnecting) ? 2 : 0;
	kern_return_t result = [self call:AthControl::Scan request:&scan response:nullptr];
	if (result == kIOReturnBusy && _panelScanRetries < 5) {
		++_panelScanRetries;
		_panelScanRetryAt = now + 0.75;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 750 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
		  if (!_panelScanRetryAt)
			  return;
		  _panelScanRetryAt = 0;
		  [self autoScanForPanel];
		});
		return;
	}
	_panelScanRetryAt = 0;
	_panelScanRetries = 0;
	if (result)
		return;
	_lastPanelScanAt = now;
	_scanCancelRequested = NO;
	_scanInProgress = YES;
	_scanStartedAt = now;
	_lastScanResultCount = status.count;
	_refresh.title = L(@"Scan");
	[self updateScanSpinner];
	[self updateStatusIcon];
	[self rebuildStatusMenu];
}
- (NSAttributedString*)networkTitleForSSID:(NSString*)ssid needsPassword:(BOOL)needsPassword width:(CGFloat)width {
	NSFont* font = [NSFont menuFontOfSize:0];
	NSMutableParagraphStyle* style = [NSMutableParagraphStyle new];
	style.tabStops = @[ [[NSTextTab alloc] initWithTextAlignment:NSTextAlignmentRight location:width options:@{}] ];
	NSDictionary* attributes = @{NSFontAttributeName : font, NSParagraphStyleAttributeName : style};
	NSMutableAttributedString* title = [[NSMutableAttributedString alloc] initWithString:ssid attributes:attributes];
	if (needsPassword) {
		NSImage* image = [NSImage imageWithSystemSymbolName:@"lock.fill" accessibilityDescription:nil];
		NSImageSymbolConfiguration* configuration = [NSImageSymbolConfiguration configurationWithPointSize:12 weight:NSFontWeightMedium scale:NSImageSymbolScaleMedium];
		if (configuration)
			image = [image imageWithSymbolConfiguration:configuration];
		if (image) {
			NSTextAttachment* attachment = [NSTextAttachment new];
			attachment.image = image;
			attachment.bounds = NSMakeRect(0, -2, 14, 14);
			[title appendAttributedString:[[NSAttributedString alloc] initWithString:@"\t" attributes:attributes]];
			[title appendAttributedString:[NSAttributedString attributedStringWithAttachment:attachment]];
		}
	}
	return title;
}
- (BOOL)networkData:(NSData*)candidate isBetterThan:(NSData*)current {
	const uint8_t *a = static_cast<const uint8_t*>(candidate.bytes), *b = static_cast<const uint8_t*>(current.bytes);
	AthApp::BSSView av, bv;
	if (!av.parse(a, candidate.length))
		return NO;
	if (!bv.parse(b, current.length))
		return YES;
	BOOL aSecure = !a[1] || a[41], bSecure = !b[1] || b[41];
	BOOL aChannelSupported = AthApp::channelSupported(a[40], _stationDFS), bChannelSupported = AthApp::channelSupported(b[40], _stationDFS);
	BOOL aUsable = aSecure && aChannelSupported, bUsable = bSecure && bChannelSupported;
	if (aUsable != bUsable)
		return aUsable;
	if (aSecure != bSecure)
		return aSecure;
	if (aChannelSupported != bChannelSupported)
		return aChannelSupported;
	uint32_t aSnr = av.snr, bSnr = bv.snr;
	return aSnr > bSnr;
}
- (void)loadNetworks {
	[self loadNetworksProgressive:NO];
}
- (void)loadNetworksProgressive:(BOOL)progressive {
	// progressive=YES runs mid-sweep: the driver's live cache keeps the previous
	// list and merges heard beacons in, so partial results are shown in place.
	AthControl::Response st{};
	if ([self call:AthControl::Status request:nullptr response:&st])
		return;
	if (!(st.flags & 2) && !progressive) {
		_status.stringValue = L(@"The scan did not complete. Try Refresh List again.");
		return;
	}
	AthControl::Response info{};
	const bool haveInfo = ![self call:AthControl::Info request:nullptr response:&info];
	_stationDFS = haveInfo && AthApp::stationDFS(info);
	const BOOL driverCancelled = haveInfo && AthApp::scanCancelled(info);
	const BOOL failed = haveInfo && AthApp::scanFailed(info);
	const BOOL cancelled = _scanCancelRequested || driverCancelled;
	_scanCancelRequested = NO;
	if (cancelled || failed) {
		if (progressive) {
			// Mid-sweep cancellation is terminal handling for the completion
			// branch in tick; keep the visible list untouched until then.
			return;
		}
		// A completed scan can now be a recoverable failure. Do not use partial
		// results for automatic connection or present them as a successful scan.
		[_rows removeAllObjects];
		[_networks removeAllItems];
		[_networks addItemWithTitle:L(@"Choose a network…")];
		_copyNetworkDetails.enabled = NO;
		_refresh.enabled = YES;
		_refresh.title = L(@"Scan again");
		_statusHeading.stringValue =
			(_session && _menuShowsConnected && !_disconnecting) ? [NSString stringWithFormat:L(@"Connected to %@"), SSIDDisplay(_connectedSSID) ?: L(@"Wi-Fi")] : L(@"Scan could not start");
		_status.stringValue = cancelled && !failed ? L(@"Scan cancelled. Scan again to find nearby networks.") : L(@"The scan did not complete. Try Refresh List again.");
		if (cancelled) {
			if (!failed && !(_session && _menuShowsConnected && !_disconnecting))
				_statusHeading.stringValue = L(@"Scan cancelled");
			NSLog(@"Ath10kConnectivity: [scan] cancel-terminal driver-cancelled=%u failed=%u", driverCancelled ? 1u : 0u, failed ? 1u : 0u);
		}
		[self updateScanSpinner];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	// Group by raw SSID and authentication type; never merge open and protected rows.
	NSMutableDictionary<NSData*, NSData*>* best = [NSMutableDictionary dictionary];
	NSMutableArray<NSData*>* order = [NSMutableArray array];
	for (uint32_t i = 0; i < st.count; ++i) {
		AthControl::Request q{};
		AthControl::Response r{};
		q.index = i;
		AthApp::BSSView view;
		if ([self call:AthControl::BSS request:&q response:&r] || !view.parse(r.data, r.length))
			continue;
		if ((view.flags & 2u) || !r.data[0])
			continue;
		NSData* ssidKey = SSIDNetworkIdentity([NSData dataWithBytes:r.data + 8 length:r.data[0]], AthApp::networkSecurity(r.data, r.length));
		NSData* data = [NSData dataWithBytes:r.data length:r.length];
		NSData* existing = best[ssidKey];
		if (existing) {
			if ([self networkData:data isBetterThan:existing])
				best[ssidKey] = data;
		} else {
			best[ssidKey] = data;
			[order addObject:ssidKey];
		}
	}
	NSData* previousSelection = _networks.selectedItem.representedObject;
	NSData* previousSSID = [previousSelection isKindOfClass:NSData.class] ? [self ssidForRow:(const uint8_t*)previousSelection.bytes] : nil;
	const auto previousSecurity = previousSSID ? AthApp::networkSecurity((const uint8_t*)previousSelection.bytes, previousSelection.length) : AthApp::Unknown;
	[_rows removeAllObjects];
	[_networks removeAllItems];
	[_networks addItemWithTitle:L(@"Choose a network…")];
	_copyNetworkDetails.enabled = NO;
	for (NSData* ssidKey in order)
		[_rows addObject:best[ssidKey]];
	for (NSData* data in _rows) {
		const uint8_t* b = static_cast<const uint8_t*>(data.bytes);
		NSString* displaySSID = TruncateMenuTextToWidth([self networkDisplayName:data], MAX(70.0, _networks.frame.size.width - 55.0));
		[_networks addItemWithTitle:displaySSID];
		NSMenuItem* item = _networks.itemArray.lastObject;
		item.representedObject = data;
		item.attributedTitle = [self networkTitleForSSID:displaySSID needsPassword:b[1] width:MAX(220.0, _networks.frame.size.width - 20.0)];
	}
	// Keep the previous selection across refreshes; otherwise fall back to the connected network.
	if (previousSSID.length)
		[self selectNetworkForSSID:previousSSID security:previousSecurity];
	if (![_networks.selectedItem.representedObject isKindOfClass:NSData.class] && _connectedSSID.length)
		[self selectNetworkForSSID:_connectedSSID security:_connectedSecurity];
	// A progressive refresh is display-only: connection decisions (switch
	// intent, auto-reconnect) run once per sweep at completion. Acting here on
	// the stale pre-scan cache would fire auto-reconnect against a target that
	// connect: then rejects while the sweep is still running — silently
	// consuming the one-shot recovery and leaving the device disconnected.
	if (progressive)
		return;
	_refresh.enabled = YES;
	_refresh.title = L(@"Scan again");
	const BOOL connectedNow = _session && _menuShowsConnected && !_disconnecting;
	if (connectedNow) {
		_statusHeading.stringValue = [NSString stringWithFormat:L(@"Connected to %@"), SSIDDisplay(_connectedSSID) ?: L(@"Wi-Fi")];
	} else {
		_statusHeading.stringValue = _rows.count ? L(@"Ready to connect") : L(@"No networks found");
		_status.stringValue = _rows.count ? @"" : L(@"The scan finished without finding networks. Try scanning again.");
	}
	[self updateScanSpinner];
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
	// A switch intent re-armed after a disconnect outranks automatic reconnect:
	// the disconnect cancelled the in-flight scan, so run it once the fresh
	// scan completes and the target reappears in the list.
	if (_pendingSwitchSSID.length && !_disconnecting && (st.flags & 1024u)) {
		NSData* target = _pendingSwitchSSID;
		const auto targetSecurity = _pendingSwitchSecurity;
		NSMutableData* targetPassword = _pendingSwitchPassword;
		NSData* fallbackRow = _pendingSwitchRow;
		_pendingSwitchSSID = nil;
		_pendingSwitchPassword = nil;
		_pendingSwitchRow = nil;
		const BOOL selected = [self selectNetworkForSSID:target security:targetSecurity];
		if (!selected && fallbackRow) {
			// The target dropped out of the fresh scan; retry from the row
			// captured before the disconnect instead of losing the intent.
			_pendingSwitchRow = fallbackRow;
		}
		if (selected || fallbackRow) {
			_autoConnectAttempted = YES;
			_connectFromRecovery = NO;
			[self clearPendingConnectPassword];
			_pendingConnectPassword = targetPassword;
			targetPassword = nil;
			[self clearPasswordField];
			_switchPreferredSSID = target;
			_switchPreferredUntil = [NSDate dateWithTimeIntervalSinceNow:120.0];
			_statusHeading.stringValue = L(@"Connecting");
			_status.stringValue = [NSString stringWithFormat:L(@"Connecting to %@"), SSIDDisplay(target)];
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
			[self connect:nil];
			return;
		}
		AthAppPasswordWipeData(targetPassword);
	}
	if (!_manualDisconnect && !_autoConnectAttempted && !_session && !_disconnecting && (st.flags & 1024u)) {
		if (_kickRecoveryPending && _kickRecoveryExcludedSSID.length)
			[self connectKickRecoveryNetwork:YES];
		else
			[self connectPreferredSavedNetwork:YES];
	}
	[self updateMenuProgress:_status.stringValue];
}
// Normal startup/reconnect uses saved priority order (preferred first).
// Kick recovery first retries the SSID that was dropped; only after that
// attempt fails does it prefer another saved profile and pick the strongest
// SNR among those alternatives, retrying the kicked profile again when no
// alternative is connectable. With exhaustedUI the no-candidate outcomes are
// surfaced here; without it the caller decides its own fallback.
- (BOOL)connectPreferredSavedNetwork:(BOOL)exhaustedUI {
	return [self connectSavedNetworkPreferringBestSignal:NO excludingSSID:nil exhaustedUI:exhaustedUI];
}
// Reconnect the SSID that just dropped, using the rows of the last scan. This
// runs once per kick (guarded by _kickOriginRetried) so a transient kick keeps
// the user on the same network instead of switching to a stronger neighbour.
- (BOOL)retryKickedSSID:(NSData*)ssid security:(AthApp::NetworkSecurity)security {
	if (_manualDisconnect || _autoConnectAttempted || _session || _disconnecting)
		return NO;
	if (!ssid.length || !AthApp::usableSecurity(security))
		return NO;
	const NSInteger index = [self rowIndexForSSID:ssid security:security];
	if (index == NSNotFound)
		return NO;
	NSData* row = _rows[(NSUInteger)index];
	if (!AthApp::matchesSavedSecurity(security, AthApp::networkSecurity((const uint8_t*)row.bytes, row.length)))
		return NO;
	const uint8_t* b = static_cast<const uint8_t*>(row.bytes);
	if (!AthApp::channelSupported(b[40], _stationDFS) || (b[1] && !b[41]))
		return NO;
	if (b[1] && ![self hasSavedPasswordForSSID:ssid])
		return NO;
	if (![self selectNetworkForSSID:ssid security:security])
		return NO;
	AthApp::BSSView view;
	const uint32_t snr = view.parse((const uint8_t*)row.bytes, row.length) ? view.snr : 0;
	_kickOriginRetried = YES;
	_autoConnectAttempted = YES;
	_connectFromRecovery = YES;
	NSLog(@"Ath10kConnectivity: [connection] kick-origin-retry snr=%u", snr);
	_statusHeading.stringValue = L(@"Reconnecting");
	_status.stringValue = [NSString stringWithFormat:L(@"Reconnecting to %@…"), SSIDDisplay(ssid)];
	[self updateMenuProgress:_status.stringValue];
	[self connect:nil];
	return YES;
}
- (BOOL)connectKickRecoveryNetwork:(BOOL)exhaustedUI {
	return [self connectSavedNetworkPreferringBestSignal:YES excludingSSID:_kickRecoveryExcludedSSID exhaustedUI:exhaustedUI];
}
- (BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignal excludingSSID:(NSData*)excludedSSID exhaustedUI:(BOOL)exhaustedUI {
	if (_manualDisconnect || _autoConnectAttempted || _session || _disconnecting)
		return NO;
	NSArray<NSData*>* profiles = [self savedNetworks];
	NSMutableArray<NSData*>* candidates = [profiles mutableCopy];
	if (!bestSignal && _switchPreferredSSID.length && [_switchPreferredUntil compare:NSDate.date] == NSOrderedDescending &&
		[profiles containsObject:_switchPreferredSSID]) {
		[candidates removeObject:_switchPreferredSSID];
		[candidates insertObject:_switchPreferredSSID atIndex:0];
	}
	_switchPreferredSSID = nil;
	NSData *selectedSSID = nil, *selectedRow = nil, *fallbackSSID = nil, *fallbackRow = nil;
	auto selectedSecurity = AthApp::Unknown, fallbackSecurity = AthApp::Unknown;
	uint32_t selectedSnr = 0, fallbackSnr = 0;
	NSUInteger selectedPriority = NSNotFound;
	NSUInteger fallbackPriority = NSNotFound;
	BOOL selectedIsAlternative = NO;
	BOOL nearby = NO;
	for (NSUInteger priority = 0; priority < candidates.count; ++priority) {
		NSData* candidateSSID = candidates[priority];
		// A saved network whose connect already failed with a password-class
		// error is skipped entirely: it must not count as nearby either, so
		// exhausting every candidate opens the panel instead of looping.
		if ([_autoConnectExcluded containsObject:candidateSSID])
			continue;
		const auto savedSecurity = [self savedSecurity:candidateSSID];
		NSInteger index = [self rowIndexForSSID:candidateSSID security:savedSecurity];
		if (index != NSNotFound)
			nearby = YES;
		if (!AthApp::usableSecurity(savedSecurity))
			continue;
		if (index == NSNotFound)
			continue;
		NSData* row = _rows[(NSUInteger)index];
		if (!AthApp::matchesSavedSecurity(savedSecurity, AthApp::networkSecurity((const uint8_t*)row.bytes, row.length)))
			continue;
		const uint8_t* b = static_cast<const uint8_t*>(row.bytes);
		if (!AthApp::channelSupported(b[40], _stationDFS) || (b[1] && !b[41]))
			continue;
		if (b[1] && ![self hasSavedPasswordForSSID:candidateSSID])
			continue;
		AthApp::BSSView view;
		const uint32_t snr = view.parse((const uint8_t*)row.bytes, row.length) ? view.snr : 0;
		if (!bestSignal) {
			selectedSnr = snr;
			selectedRow = row;
			selectedSSID = candidateSSID;
			selectedSecurity = savedSecurity;
			selectedPriority = priority;
			break;
		}
		const BOOL alternative = !excludedSSID.length || ![candidateSSID isEqualToData:excludedSSID];
		if (alternative) {
			if (!selectedRow || snr > selectedSnr) {
				selectedSnr = snr;
				selectedRow = row;
				selectedSSID = candidateSSID;
				selectedSecurity = savedSecurity;
				selectedPriority = priority;
				selectedIsAlternative = YES;
			}
		} else if (!fallbackRow) {
			fallbackSnr = snr;
			fallbackRow = row;
			fallbackSSID = candidateSSID;
			fallbackSecurity = savedSecurity;
			fallbackPriority = priority;
		}
	}
	if (bestSignal && !selectedRow && fallbackRow) {
		selectedSnr = fallbackSnr;
		selectedRow = fallbackRow;
		selectedSSID = fallbackSSID;
		selectedSecurity = fallbackSecurity;
		selectedPriority = fallbackPriority;
		selectedIsAlternative = NO;
	}
	if (selectedRow) {
		if (![self selectNetworkForSSID:selectedSSID security:selectedSecurity])
			return NO;
		[self resetPasswordControlsForRow:_networks.selectedItem.representedObject];
		if (bestSignal)
			NSLog(@"Ath10kConnectivity: [connection] kick-recovery-start priority=%lu snr=%u alternate=%d", (unsigned long)selectedPriority, selectedSnr, selectedIsAlternative ? 1 : 0);
		else
			NSLog(@"Ath10kConnectivity: [connection] auto-reconnect-start priority=%lu snr=%u", (unsigned long)selectedPriority, selectedSnr);
		_autoConnectAttempted = YES;
		_connectFromRecovery = YES;
		_kickRecoveryPending = NO;
		_kickRecoveryExcludedSSID = nil;
		_statusHeading.stringValue = L(@"Reconnecting");
		if (bestSignal && selectedIsAlternative)
			_status.stringValue = [NSString stringWithFormat:L(@"Reconnecting to %@, the strongest available saved network…"), SSIDDisplay(selectedSSID)];
		else if (!bestSignal && [selectedSSID isEqualToData:profiles.firstObject])
			_status.stringValue = [NSString stringWithFormat:L(@"Reconnecting to %@, the preferred saved network…"), SSIDDisplay(selectedSSID)];
		else
			_status.stringValue = [NSString stringWithFormat:L(@"Reconnecting to %@…"), SSIDDisplay(selectedSSID)];
		[self updateMenuProgress:_status.stringValue];
		[self connect:nil];
		return YES;
	}
	if (exhaustedUI) {
		if (nearby) {
			_kickRecoveryPending = NO;
			_kickRecoveryExcludedSSID = nil;
			_statusHeading.stringValue = L(@"Saved network needs attention");
			_status.stringValue = L(@"Confirm the saved network security by selecting and connecting manually. Automatic reconnect "
									@"requires a matching security profile and available password.");
		} else if (profiles.count) {
			_statusHeading.stringValue = L(@"Waiting for saved network");
			_status.stringValue = L(@"None of your saved networks is in range. Scan again to retry automatic reconnect.");
			if (_kickRecoveryPending) {
				// Everything saved was dropped or disappeared after the kick.
				// Hand control back to the user with the panel open.
				_kickRecoveryPending = NO;
				_kickRecoveryExcludedSSID = nil;
				_autoConnectAttempted = YES;
				[self showWindow:nil];
			}
		}
	}
	return NO;
}
- (void)connect:(id)sender {
	// A user-acted entry (menu button click) supersedes any stale recovery
	// attribution; automatic callers pass nil and set the flag themselves.
	if (sender) {
		_connectFromRecovery = NO;
		_kickRecoveryPending = NO;
		_kickRecoveryExcludedSSID = nil;
		_kickOriginRetried = NO;
	}
	if (_wakeRecoveryPending) {
		[self discardConnectSecrets];
		return;
	}
	[NSApp activateIgnoringOtherApps:YES];
	NSData* selectedData = _pendingSwitchRow;
	_pendingSwitchRow = nil;
	if (!selectedData) {
		selectedData = _networks.selectedItem.representedObject;
		if (![selectedData isKindOfClass:NSData.class] || [_rows indexOfObjectIdenticalTo:selectedData] == NSNotFound) {
			[self discardConnectSecrets];
			return;
		}
	}
	const uint8_t* b = (const uint8_t*)selectedData.bytes;
	AthApp::BSSView view;
	if (!view.parse(b, selectedData.length) || !b[0] || (view.flags & 2u)) {
		[self discardConnectSecrets];
		return;
	}
	[self refreshStationDFS];
	uint8_t channel = b[40];
	if (!AthApp::channelSupported(channel, _stationDFS)) {
		[self discardConnectSecrets];
		_statusHeading.stringValue = L(@"Channel not supported");
		_status.stringValue = L(@"The driver has not enabled DFS association. Choose a non-DFS channel.");
		return;
	}
	const auto selectedSecurity = AthApp::networkSecurity(b, selectedData.length);
	if (!AthApp::usableSecurity(selectedSecurity)) {
		[self discardConnectSecrets];
		_statusHeading.stringValue = L(@"Security not supported");
		_status.stringValue = L(@"This driver needs WPA2-Personal with AES/CCMP pairwise. TKIP is supported only for the group key; WPA3, "
								@"required PMF, TKIP-only pairwise, and enterprise networks are unsupported.");
		return;
	}
	NSData* selectedSSID = [self ssidForRow:b];
	if (_session || _disconnecting) {
		if (!selectedSSID.length) {
			[self discardConnectSecrets];
			return;
		}
		NSMutableData* password = nil;
		if (b[1]) {
			password = [self takeConnectionPasswordForSSID:selectedSSID];
			if (!AthAppPasswordLengthValid(password)) {
				const BOOL hadPassword = password.length > 0;
				const BOOL saved = AthApp::matchesSavedSecurity([self savedSecurity:selectedSSID], selectedSecurity);
				AthAppPasswordWipeData(password);
				password = nil;
				if (!hadPassword) {
					_statusHeading.stringValue = L(@"Password needed");
					_status.stringValue = saved ? L(@"The saved password is unavailable. Enter a new password, then click Connect.") : L(@"Enter the password for this WPA2 network, then click Connect.");
				} else
					_status.stringValue = L(@"WPA2 passwords must be 8 to 63 bytes long.");
				[self discardConnectSecrets];
				[self showWindow:nil];
				[_window makeFirstResponder:_password];
				return;
			}
		} else
			[self discardConnectSecrets];
		_pendingSwitchSSID = [selectedSSID copy];
		_pendingSwitchSecurity = selectedSecurity;
		[self clearPendingSwitchPassword];
		_pendingSwitchPassword = password;
		// Keep the BSS row captured before the disconnect: the teardown cancels
		// the in-flight scan, so reconnecting from this cached row avoids a full
		// 10+ second scan before the switch can even start.
		_pendingSwitchRow = selectedData;
		if (!_disconnecting) {
			[self disconnect:nil];
			if (!_disconnecting) {
				_pendingSwitchSSID = nil;
				[self clearPendingSwitchPassword];
				_pendingSwitchRow = nil;
				return;
			}
			_statusHeading.stringValue = L(@"Disconnecting…");
			_status.stringValue = [NSString stringWithFormat:L(@"Disconnecting from %@ before connecting to %@…"), SSIDDisplay(_connectedSSID) ?: L(@"the current network"), SSIDDisplay(selectedSSID)];
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
		} else {
			_statusHeading.stringValue = L(@"Disconnecting…");
			_status.stringValue = [NSString stringWithFormat:L(@"Connecting to %@"), SSIDDisplay(selectedSSID)];
			[self updateMenuProgress:_status.stringValue];
		}
		return;
	}
	AthControl::Response status{};
	if ([self call:AthControl::Status request:nullptr response:&status]) {
		[self discardConnectSecrets];
		return;
	}
	if (!(status.flags & 1)) {
		[self discardConnectSecrets];
		NSString* reason = ErrorText(status.error);
		[self fail:[NSString stringWithFormat:L(@"The driver stopped: %@. Reload it or restart before connecting."), reason.length ? reason : L(@"Unknown error")]];
		return;
	}
	if (!(status.flags & 1024u)) {
		[self discardConnectSecrets];
		_statusHeading.stringValue = L(@"Wi-Fi unavailable");
		_status.stringValue = L(@"Enable Wi-Fi and the network interface before scanning or connecting.");
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (!(status.flags & 2)) {
		// 扫描未完成时仍然发起 Connect：驱动会取消扫描并返回 busy（连接抢占
		// 扫描），由下面的 busy 路径与 checkConnectRetry 重试。以前在这里直接
		// 返回，菜单点击（打开菜单会触发自动扫描）看起来就没有任何反应。
		NSLog(@"Ath10kConnectivity: [connection] connect-scan-in-progress flags=0x%x", (unsigned)status.flags);
	}
	_secure = b[1];
	_pendingSSID = selectedSSID;
	[self clearPasswordForSave];
	_didSaveCredentials = NO;
	if (_secure) {
		NSMutableData* password = [self takeConnectionPasswordForSSID:selectedSSID];
		if (!AthAppPasswordLengthValid(password)) {
			const BOOL hadPassword = password.length > 0;
			const BOOL saved = AthApp::matchesSavedSecurity([self savedSecurity:selectedSSID], selectedSecurity);
			AthAppPasswordWipeData(password);
			password = nil;
			if (!hadPassword) {
				_statusHeading.stringValue = L(@"Password needed");
				_status.stringValue = saved ? L(@"The saved password is unavailable. Enter a new password, then click Connect.") : L(@"Enter the password for this WPA2 network, then click Connect.");
			} else
				_status.stringValue = L(@"WPA2 passwords must be 8 to 63 bytes long.");
			[self discardConnectSecrets];
			[self showWindow:nil];
			[_window makeFirstResponder:_password];
			return;
		}
		_passwordForSave = AthAppPasswordCopyData(password);
		uint8_t pmk[32]{}, nonce[32]{};
		bool ok = CCKeyDerivationPBKDF(kCCPBKDF2, static_cast<const char*>(password.bytes), password.length, b + 8, b[0], kCCPRFHmacAlgSHA1, 4096, pmk, 32) == kCCSuccess;
		ok = ok && SecRandomCopyBytes(kSecRandomDefault, 32, nonce) == errSecSuccess;
		ok = ok && _supplicant.begin(pmk, nonce, status.local, b + 2, b + 44, view.rsnLength);
		AthSecurity::wipe(pmk, 32);
		AthSecurity::wipe(nonce, 32);
		AthAppPasswordWipeData(password);
		password = nil;
		[self clearPasswordField];
		if (!ok) {
			_status.stringValue = L(@"Could not start WPA2 negotiation.");
			_pendingSSID = nil;
			[self clearPasswordForSave];
			return;
		}
	} else
		[self discardConnectSecrets];
	AthControl::Request q{};
	q.length = 8 + b[0];
	memcpy(q.data, b, q.length);
	kern_return_t r = [self call:AthControl::Connect request:&q response:nullptr];
	NSLog(@"Ath10kConnectivity: [connection] connect-request result=0x%x", (unsigned)r);
	if (r == kIOReturnBusy) {
		// The previous link teardown may still be running, or the driver worker
		// briefly owns the work loop gate — both are transient and the retry
		// path recovers them. The supplicant already holds the keys derived
		// from the entered password, so keep the whole prepared state and
		// re-issue Connect instead of dropping the attempt.
		AthControl::Response busy{};
		const BOOL busyFlags = ![self call:AthControl::Status request:nullptr response:&busy];
		NSLog(@"Ath10kConnectivity: [connection] connect-busy flags=0x%x disconnect=%d", busyFlags ? (unsigned)busy.flags : 0u, busyFlags && (busy.flags & 64u) ? 1 : 0);
		_pendingConnectRetryRequest = q;
		_connectRetrySecurity = selectedSecurity;
		_connectRetryActive = YES;
		_connectRetryAttempts = 0;
		_statusHeading.stringValue = L(@"Finishing the previous disconnect…");
		_status.stringValue = [NSString stringWithFormat:L(@"Will connect to %@ automatically when the disconnect completes."), SSIDDisplay(_pendingSSID) ?: L(@"network")];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		[self scheduleConnectRetry];
		return;
	}
	if (r) {
		_supplicant.reset();
		AthControl::Response detail{};
		kern_return_t query = [self call:AthControl::Status request:nullptr response:&detail];
		NSLog(@"Ath10kConnectivity: [connection] connect-failed result=0x%x flags=0x%x stage=%u", (unsigned)r, query ? 0u : (unsigned)detail.flags, query ? 0u : (unsigned)detail.stage);
		if (!query && strcmp(detail.error, "none")) {
			NSString* reason = ErrorText(detail.error);
			_status.stringValue = [NSString stringWithFormat:L(@"Could not start: %@ (0x%x). Reload or restart if the runtime has stopped."), reason.length ? reason : L(@"Unknown error"), r];
		} else if (r == kIOReturnExclusiveAccess)
			_status.stringValue = L(@"A session is already active. Disconnect from the app that started it.");
		else if (r == kIOReturnNotReady)
			_status.stringValue = L(@"The interface is not ready. Enable its network service in macOS and wait for the scan.");
		else
			_status.stringValue = [NSString stringWithFormat:L(@"Could not start (0x%x). See the test-runtime.sh diagnostics."), r];
		_pendingSSID = nil;
		[self clearPasswordForSave];
		return;
	}
	_failed = NO;
	_keysSubmitted = NO;
	_m4Sent = NO;
	_authorized = NO;
	_pendingLength = 0;
	[self clearRekeyState];
	[self resetTrafficRate];
	_manualDisconnect = NO;
	_session = YES;
	_connectedSSID = _pendingSSID;
	_connectedSecurity = selectedSecurity;
	[self selectNetworkForSSID:_connectedSSID security:_connectedSecurity];
	_statusHeading.stringValue = L(@"Connecting");
	_status.stringValue = L(@"Associating with the selected network…");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)scheduleConnectRetry {
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
	  [self checkConnectRetry];
	});
}
- (void)checkConnectRetry {
	if (!_connectRetryActive)
		return;
	if (_wakeRecoveryPending || _session || _disconnecting) {
		_connectRetryActive = NO;
		_supplicant.reset();
		_pendingSSID = nil;
		[self clearPasswordForSave];
		return;
	}
	AthControl::Response st{};
	if ([self call:AthControl::Status request:nullptr response:&st]) {
		[self scheduleConnectRetry];
		return;
	}
	if (st.flags & 64u) {
		if (++_connectRetryAttempts >= 60) {
			_connectRetryActive = NO;
			_supplicant.reset();
			_pendingSSID = nil;
			[self clearPasswordForSave];
			_statusHeading.stringValue = L(@"Could not connect yet");
			_status.stringValue = L(@"The previous disconnect did not finish in time. Try connecting again.");
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
			return;
		}
		[self scheduleConnectRetry];
		return;
	}
	_connectRetryActive = NO;
	if (!(st.flags & 1u)) {
		_supplicant.reset();
		_pendingSSID = nil;
		[self clearPasswordForSave];
		[self fail:L(@"The driver stopped before the disconnect finished. Reload it or restart before connecting.")];
		return;
	}
	if (!(st.flags & 1024u)) {
		_supplicant.reset();
		_pendingSSID = nil;
		[self clearPasswordForSave];
		_statusHeading.stringValue = L(@"Wi-Fi unavailable");
		_status.stringValue = L(@"Enable Wi-Fi and the network interface before scanning or connecting.");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	AthControl::Request q = _pendingConnectRetryRequest;
	kern_return_t r = [self call:AthControl::Connect request:&q response:nullptr];
	NSLog(@"Ath10kConnectivity: [connection] connect-retry result=0x%x", (unsigned)r);
	if (r == kIOReturnBusy) {
		// 扫描取消/上一轮 teardown 仍在收尾：保持重试上下文再试。
		_connectRetryActive = YES;
		if (++_connectRetryAttempts >= 60) {
			_connectRetryActive = NO;
			_supplicant.reset();
			_pendingSSID = nil;
			[self clearPasswordForSave];
			_statusHeading.stringValue = L(@"Could not connect yet");
			_status.stringValue = L(@"The scan or previous disconnect did not finish in time. Try connecting again.");
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
			return;
		}
		[self scheduleConnectRetry];
		return;
	}
	if (r) {
		_supplicant.reset();
		_pendingSSID = nil;
		[self clearPasswordForSave];
		_status.stringValue = [NSString stringWithFormat:L(@"Could not start (0x%x). Try connecting again."), r];
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		return;
	}
	_failed = NO;
	_keysSubmitted = NO;
	_m4Sent = NO;
	_authorized = NO;
	_pendingLength = 0;
	[self clearRekeyState];
	[self resetTrafficRate];
	_manualDisconnect = NO;
	_session = YES;
	_connectedSSID = _pendingSSID;
	_connectedSecurity = _connectRetrySecurity;
	[self selectNetworkForSSID:_connectedSSID security:_connectedSecurity];
	_statusHeading.stringValue = L(@"Connecting");
	_status.stringValue = L(@"Associating with the selected network…");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)disconnect:(id)sender {
	(void)sender;
	if (_wakeRecoveryPending || !_session || _disconnecting)
		return;
	kern_return_t r = [self call:AthControl::Disconnect request:nullptr response:nullptr];
	NSLog(@"Ath10kConnectivity: [connection] disconnect-request result=0x%x", (unsigned)r);
	if (r) {
		_status.stringValue = [NSString stringWithFormat:L(@"Could not start disconnecting (0x%x). Wait for the current connection to finish."), r];
		return;
	}
	_manualDisconnect = (_pendingSwitchSSID.length == 0);
	_disconnecting = YES;
	_disconnect.enabled = NO;
	[self resetTrafficRate];
	_supplicant.reset();
	AthSecurity::wipe(_pending, sizeof(_pending));
	[self clearRekeyState];
	_pendingLength = 0;
	[self clearPasswordField];
	[self clearPasswordForSave];
	[self clearPendingConnectPassword];
	_statusHeading.stringValue = L(@"Disconnecting");
	_status.stringValue = L(@"Waiting for the device to confirm disconnection…");
	[self updateMenuProgress:_status.stringValue];
	[self rebuildStatusMenu];
}
- (void)tick:(NSTimer*)timer {
	(void)timer;
	BOOL animating = !_failed && (_waitingForDriver || (_session && !_disconnecting && !_menuShowsConnected));
	if (animating) {
		++_statusIconCycle;
		[self updateStatusIcon];
	}
	if (_wakeRecoveryPending) {
		[self recoverAfterWake];
		[self updateStatusIcon];
		return;
	}
	if (!_driver || _failed) {
		// A failed or closed driver can never report scan completion, and this early
		// return skips the scan timeouts below. Leaving the scan states armed would
		// spin the Cancel button forever, so disarm them exactly once per cycle.
		if (_scanInProgress || _scanCancelRequested || _waitingForInitialScan) {
			_scanInProgress = NO;
			_scanCancelRequested = NO;
			_waitingForInitialScan = NO;
			_refresh.title = L(@"Scan again");
		}
		[self updateScanSpinner];
		[self updateStatusIcon];
		return;
	}
	[self updateScanSpinner];
	AthControl::Response status{};
	kern_return_t statusResult = [self call:AthControl::Status request:nullptr response:&status];
	if (_waitingForDriver) {
		if (_wakeFreshScan && NSProcessInfo.processInfo.systemUptime > _wakeDeadline) {
			_waitingForDriver = NO;
			_wakeRecoveryPending = YES;
			_wakeNextCheckAt = 0;
			[self recoverAfterWake];
			return;
		}
		if (statusResult == kIOReturnNotReady) {
			if (NSProcessInfo.processInfo.systemUptime - _scanStartedAt > 600) {
				_waitingForDriver = NO;
				_refresh.enabled = YES;
				_refresh.title = L(@"Scan");
				_statusHeading.stringValue = L(@"Driver startup timed out");
				_status.stringValue = L(@"The Wi-Fi driver did not become ready within 10 minutes. Check the boot log before restarting.");
				[self updateMenuProgress:_status.stringValue];
				[self rebuildStatusMenu];
			}
			return;
		}
		if (statusResult) {
			[self fail:L(@"Lost communication with the kext during driver startup.")];
			return;
		}
		_waitingForDriver = NO;
		_wifiNetworkAvailable = (status.flags & 1024u) != 0;
		[self updateWiFiEnabledControl:(status.flags & 1u) != 0];
		_connect.enabled = YES;
		_networks.enabled = YES;
		_password.enabled = YES;
		_refresh.enabled = YES;
		_statusHeading.stringValue = L(@"Driver ready");
		_status.stringValue = L(@"The adapter is ready. Checking for nearby networks…");
		[self updateMenuProgress:_status.stringValue];
		[self rebuildStatusMenu];
		if (_wakeFreshScan) {
			_wakeRecoveryPending = YES;
			_wakeNextCheckAt = NSProcessInfo.processInfo.systemUptime;
		} else
			[self initialScanOrLoad];
		return;
	}
	if (statusResult) {
		_wifiNetworkAvailable = NO;
		[self updateWiFiEnabledControl:NO];
		[self fail:L(@"Lost communication with the kext.")];
		return;
	}
	BOOL networkAvailable = (status.flags & 1024u) != 0;
	BOOL networkAvailabilityChanged = (_wifiNetworkAvailable != networkAvailable);
	_wifiNetworkAvailable = networkAvailable;
	[self updateWiFiEnabledControl:(status.flags & 1u) != 0];
	if (status.flags & 1u)
		_autoRecoveryGenerations = 0;
	if (networkAvailabilityChanged)
		[self rebuildStatusMenu];
	if (_showTrafficRate.state == NSControlStateValueOn) {
		[self sampleTrafficRateForStatus:status];
		[self updateStatusIcon];
	}
	if (!(status.flags & 1u)) {
		[self beginRecoveryWithHeading:L(@"Wi-Fi adapter inactive") message:L(@"The kext is loaded, but the adapter service is inactive. Attempting a safe recovery…")];
		return;
	}
	if (!(status.flags & 1024u) && !(_waitingForInitialScan && !(status.flags & 2u))) {
		// Do not run WPA2 negotiation or report a normal intentional shutdown as
		// an association failure. Kext owns cancellation and DMA/peer teardown.
		const BOOL changed = _session || _menuShowsConnected || _scanInProgress || _waitingForInitialScan ||
							 (![_statusHeading.stringValue isEqualToString:L(@"Wi-Fi unavailable")] && ![_statusHeading.stringValue isEqualToString:L(@"Ath10k Wi-Fi disabled")]);
		_session = NO;
		_secure = NO;
		_disconnecting = NO;
		_menuShowsConnected = NO;
		_connectedSSID = nil;
		_keysSubmitted = NO;
		_m4Sent = NO;
		_authorized = NO;
		_pendingLength = 0;
		_pendingSSID = nil;
		[self clearPasswordForSave];
		_pendingSwitchSSID = nil;
		[self clearPendingSwitchPassword];
		[self clearPendingConnectPassword];
		_pendingSwitchRow = nil;
		_supplicant.reset();
		AthSecurity::wipe(_pending, sizeof(_pending));
		[self clearRekeyState];
		_scanInProgress = NO;
		_scanCancelRequested = NO;
		_waitingForInitialScan = NO;
		_disconnect.enabled = NO;
		const BOOL canUseWiFi = _wifiEnabledKnown && _wifiEnabled && (status.flags & 1u);
		_connect.enabled = canUseWiFi;
		_networks.enabled = canUseWiFi;
		_password.enabled = canUseWiFi;
		_refresh.enabled = canUseWiFi;
		_refresh.title = L(@"Scan");
		if (changed) {
			if (_wifiEnabledKnown && !_wifiEnabled) {
				_statusHeading.stringValue = L(@"Ath10k Wi-Fi disabled");
				_status.stringValue = L(@"Turn Wi-Fi on to scan or connect.");
			} else {
				_statusHeading.stringValue = L(@"Wi-Fi unavailable");
				_status.stringValue = L(@"Enable the macOS network interface before scanning or connecting.");
			}
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
		}
		return;
	}
	if (_wifiEnableScanPending && (status.flags & 1024u)) {
		_wifiEnableScanPending = NO;
		_connect.enabled = YES;
		_networks.enabled = YES;
		_password.enabled = YES;
		_refresh.enabled = YES;
		_refresh.title = L(@"Scan");
		[self initialScanOrLoad];
		return;
	}
	if (_scanInProgress) {
		if (status.flags & 2) {
			_scanInProgress = NO;
			[self loadNetworks];
			return;
		}
		// Beacons heard during the sweep merge into the driver's live cache.
		// Surface new entries as they arrive instead of waiting for completion;
		// the finished sweep still replaces the list wholesale.
		if (status.count > _lastScanResultCount) {
			_lastScanResultCount = status.count;
			[self loadNetworksProgressive:YES];
			return;
		}
		if (NSProcessInfo.processInfo.systemUptime - _scanStartedAt > 60) {
			_scanInProgress = NO;
			_refresh.enabled = YES;
			_refresh.title = L(@"Scan again");
			_statusHeading.stringValue = L(@"Scan timed out");
			_status.stringValue = L(@"No scan result arrived within a minute. Try scanning again.");
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
		}
		return;
	}
	if (_waitingForInitialScan) {
		if (status.flags & 2) {
			_waitingForInitialScan = NO;
			[self loadNetworks];
			return;
		}
		if (NSProcessInfo.processInfo.systemUptime - _scanStartedAt > 60) {
			_waitingForInitialScan = NO;
			_refresh.enabled = YES;
			_refresh.title = L(@"Scan again");
			_statusHeading.stringValue = L(@"Scan still preparing");
			_status.stringValue = L(@"The driver's first scan is taking longer than expected. Try scanning again shortly.");
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
		}
		return;
	}
	if (_disconnecting) {
		if (status.flags & 64)
			return;
		if (status.stage != 0) {
			[self fail:L(@"Disconnect ended in an unexpected state. Check the diagnostics.")];
			return;
		}
		NSLog(@"Ath10kConnectivity: [connection] disconnect-complete");
		NSData* switchSSID = _pendingSwitchSSID;
		const auto switchSecurity = _pendingSwitchSecurity;
		NSMutableData* switchPassword = _pendingSwitchPassword;
		NSData* switchRow = _pendingSwitchRow;
		_pendingSwitchSSID = nil;
		_pendingSwitchPassword = nil;
		_pendingSwitchRow = nil;
		_session = NO;
		_disconnecting = NO;
		_secure = NO;
		_keysSubmitted = NO;
		_m4Sent = NO;
		_authorized = NO;
		_connect.enabled = YES;
		_networks.enabled = YES;
		_password.enabled = YES;
		_refresh.enabled = YES;
		_pendingSSID = nil;
		[self clearPasswordForSave];
		_connectedSSID = nil;
		_menuShowsConnected = NO;
		_statusHeading.stringValue = L(@"Disconnected");
		_status.stringValue = L(@"Select a network and connect again. You do not need to reload the driver.");
		[self updateMenuProgress:_status.stringValue];
		if (switchSSID.length) {
			AthControl::Response st{};
			const BOOL scanReady = ![self call:AthControl::Status request:nullptr response:&st] && (st.flags & 2u) && (st.flags & 1024u);
			BOOL selected = scanReady && [self selectNetworkForSSID:switchSSID security:switchSecurity];
			if (!selected && switchRow) {
				// Fast path: the disconnect cancelled the in-flight scan, so
				// connect from the row captured before the teardown instead of
				// waiting for a fresh full scan to finish.
				_pendingSwitchRow = switchRow;
				selected = YES;
			}
			if (selected) {
				NSLog(@"Ath10kConnectivity: [connection] switch-connect scan-ready=%d row-cached=%d", scanReady ? 1 : 0, (switchRow && !scanReady) ? 1 : 0);
				[self clearPendingConnectPassword];
				_pendingConnectPassword = switchPassword;
				switchPassword = nil;
				[self clearPasswordField];
				_switchPreferredSSID = switchSSID;
				_switchPreferredUntil = [NSDate dateWithTimeIntervalSinceNow:120.0];
				_statusHeading.stringValue = L(@"Connecting");
				_status.stringValue = [NSString stringWithFormat:L(@"Connecting to %@"), SSIDDisplay(switchSSID)];
				[self updateMenuProgress:_status.stringValue];
				[self rebuildStatusMenu];
				[self connect:nil];
				return;
			}
			// The disconnect cancels any in-flight scan, so the target may be
			// missing from a stale list. Keep the switch intent; the next scan
			// completion re-runs it before automatic reconnect (loadNetworks).
			_pendingSwitchSSID = switchSSID;
			_pendingSwitchSecurity = switchSecurity;
			_pendingSwitchPassword = switchPassword;
			_statusHeading.stringValue = L(@"Connecting");
			_status.stringValue = [NSString stringWithFormat:L(@"Connecting to %@"), SSIDDisplay(switchSSID)];
			[self updateMenuProgress:_status.stringValue];
			[self rebuildStatusMenu];
			[self refresh:nil];
			return;
		}
		AthAppPasswordWipeData(switchPassword);
		[self rebuildStatusMenu];
		return;
	}
	if (!_session) {
		[self updateMenuProgress:_status.stringValue];
		return;
	}
	if (status.stage == 0 && !(status.flags & 64)) {
		NSLog(@"Ath10kConnectivity: [connection] connect-stage-failed stage=%u error=%s ap-kick=%d", status.stage, status.error, IsAPKickError(status.error) ? 1 : 0);
		NSString* reason = status.error[0] && strcmp(status.error, "none") ? (ErrorText(status.error) ?: L(@"Unknown error")) : L(@"The driver ended this connection attempt before WPA2 key exchange began. Try the connection once more; if it repeats, collect the Ath10k diagnostics.");
		[self failConnection:reason ssid:_connectedSSID ?: _pendingSSID security:_connectedSecurity apKick:IsAPKickError(status.error)];
		return;
	}
	if (status.stage == 11) {
		NSLog(@"Ath10kConnectivity: [connection] connect-stage-failed stage=%u error=%s ap-kick=%d", status.stage, status.error, IsAPKickError(status.error) ? 1 : 0);
		NSString* reason = status.error[0] && strcmp(status.error, "none") ? (ErrorText(status.error) ?: L(@"Unknown error")) : L(@"The access point rejected or timed out the connection.");
		[self failConnection:reason ssid:_connectedSSID ?: _pendingSSID security:_connectedSecurity apKick:IsAPKickError(status.error)];
		return;
	}
	_disconnect.enabled = (status.flags & 128) && (status.flags & 4);
	if (_secure) {
		const uint64_t securityNowMs = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000.0);
		if (_supplicant.expirePairwiseAttempt(securityNowMs)) {
			// Only an unverified M1 candidate can expire. Drop its unsent M2, keep
			// the established driver keys, and release/reuse the EAPOL hold below.
			AthSecurity::wipe(_pending, sizeof(_pending));
			_pendingLength = 0;
		}
		for (unsigned i = 0; i < 4 && !_pendingLength && !_rekeyKeysReady && !_rekeyResponsePending; ++i) {
			AthControl::Response rx{};
			if ([self call:AthControl::ReceiveEAPOL request:nullptr response:&rx])
				break;
			auto result = _supplicant.receiveAt(rx.data, rx.length, securityNowMs);
			if (result == AthSecurity::Supplicant<MacCrypto>::Fatal) {
				NSString* reason = ErrorText(_supplicant.error);
				[self failConnection:reason.length ? reason : L(@"Unknown error") ssid:_connectedSSID ?: _pendingSSID security:_connectedSecurity apKick:NO];
				return;
			}
			if (result == AthSecurity::Supplicant<MacCrypto>::Keys) {
				AthControl::Request keys{};
				keys.length = AthSecurity::Supplicant<MacCrypto>::keyPayloadLength;
				memcpy(keys.data, _supplicant.keys, keys.length);
				kern_return_t r = [self call:AthControl::InstallKeys request:&keys response:nullptr];
				AthSecurity::wipe(keys.data, sizeof(keys.data));
				AthSecurity::wipe(_supplicant.keys, sizeof(_supplicant.keys));
				if (r) {
					[self fail:L(@"The kext rejected key installation.")];
					return;
				}
				_keysSubmitted = YES;
			}
			if (result == AthSecurity::Supplicant<MacCrypto>::GroupKeys || result == AthSecurity::Supplicant<MacCrypto>::PairKeys) {
				memcpy(_pendingRekeyKeys, _supplicant.keys, sizeof(_pendingRekeyKeys));
				_pendingRekeyOperation = result == AthSecurity::Supplicant<MacCrypto>::GroupKeys ? AthControl::RekeyGroup : AthControl::RekeyPair;
				_rekeyKeysReady = YES;
				_rekeyResponsePending = YES;
				AthSecurity::wipe(_supplicant.keys, sizeof(_supplicant.keys));
			}
			if (result == AthSecurity::Supplicant<MacCrypto>::Keys || result == AthSecurity::Supplicant<MacCrypto>::Reply || result == AthSecurity::Supplicant<MacCrypto>::GroupKeys ||
				result == AthSecurity::Supplicant<MacCrypto>::PairKeys) {
				memcpy(_pending, _supplicant.output, _supplicant.outputLength);
				_pendingLength = _supplicant.outputLength;
				_pendingEAPOLSince = NSProcessInfo.processInfo.systemUptime;
			}
			if (_rekeyKeysReady)
				break;
		}
		// Bound a permanently Busy reply or failed hold release. Do not leave the
		// controlled port's ordinary output stalled forever if firmware cannot drain.
		if ((_pendingLength || _securityHold) && NSProcessInfo.processInfo.systemUptime - _pendingEAPOLSince >= 15.0) {
			[self failConnection:L(@"WPA2 EAPOL response timed out while waiting for the adapter.") ssid:_connectedSSID ?: _pendingSSID security:_connectedSecurity apKick:NO];
			return;
		}
		// Stop admitting ordinary TX before waiting for CE4 to drain. Otherwise
		// SendEAPOL can remain Busy forever during sustained traffic / pairwise M1.
		if (_pendingLength && !_securityHold) {
			AthControl::Request hold{};
			hold.index = 1;
			kern_return_t r = [self call:AthControl::SecurityHold request:&hold response:nullptr];
			if (r == kIOReturnBusy || r == kIOReturnNotReady)
				return;
			if (r) {
				[self fail:L(@"Could not pause data TX for WPA2 key exchange.")];
				return;
			}
			_securityHold = YES;
		}
		if (_rekeyKeysReady) {
			AthControl::Request rekey{};
			rekey.length = sizeof(_pendingRekeyKeys);
			memcpy(rekey.data, _pendingRekeyKeys, sizeof(_pendingRekeyKeys));
			kern_return_t r = [self call:_pendingRekeyOperation request:&rekey response:nullptr];
			AthSecurity::wipe(rekey.data, sizeof(rekey.data));
			if (!r) {
				AthSecurity::wipe(_pendingRekeyKeys, sizeof(_pendingRekeyKeys));
				_pendingRekeyOperation = 0;
				_rekeyKeysReady = NO;
			} else if (r != kIOReturnBusy && r != kIOReturnNotReady) {
				[self fail:L(@"The kext rejected the WPA2 key renewal.")];
				return;
			}
		}
		BOOL maySend = _rekeyResponsePending ? status.phase >= 5 : (!_keysSubmitted || status.phase >= 3);
		if (_pendingLength && !_rekeyKeysReady && maySend) {
			AthControl::Request tx{};
			tx.length = (uint32_t)_pendingLength;
			memcpy(tx.data, _pending, _pendingLength);
			kern_return_t r = [self call:AthControl::SendEAPOL request:&tx response:nullptr];
			if (!r) {
				_pendingLength = 0;
				if (_rekeyResponsePending)
					_rekeyResponsePending = NO;
				else if (_keysSubmitted)
					_m4Sent = YES;
			} else if (r != kIOReturnBusy && r != kIOReturnNotReady) {
				[self failConnection:L(@"Failed to send the EAPOL response.") ssid:_connectedSSID ?: _pendingSSID security:_connectedSecurity apKick:NO];
				return;
			}
		}
		if (_securityHold && !_pendingLength && !_rekeyKeysReady && !_rekeyResponsePending) {
			AthControl::Request hold{};
			hold.index = 0;
			kern_return_t r = [self call:AthControl::SecurityHold request:&hold response:nullptr];
			if (r == kIOReturnBusy || r == kIOReturnNotReady)
				return;
			if (r) {
				[self fail:L(@"Could not resume data TX after WPA2 key exchange.")];
				return;
			}
			_securityHold = NO;
			_pendingEAPOLSince = 0;
		}
		if (_m4Sent && !_authorized && !(status.flags & 8) && status.phase == 3) {
			kern_return_t r = [self call:AthControl::Authorize request:nullptr response:nullptr];
			if (!r)
				_authorized = YES;
		}
	}
	BOOL nowConnected = (status.flags & 4) != 0;
	if (nowConnected != _menuShowsConnected) {
		_menuShowsConnected = nowConnected;
		if (nowConnected) {
			_signalDbm = INT32_MIN;
			_lastSignalQueryAt = 0;
			NSLog(@"Ath10kConnectivity: [connection] link-authorized");
			_autoConnectExcluded = nil;
			_connectFromRecovery = NO;
			_kickCacheRetryDone = NO;
			_kickOriginRetried = NO;
			_kickRecoveryExcludedSSID = nil;
			// The password-reentry prompt closes itself once the new password authorizes.
			if (_promptPanelOpen) {
				_promptPanelOpen = NO;
				[_window orderOut:nil];
			}
		} else {
			[self resetTrafficRate];
			NSLog(@"Ath10kConnectivity: [connection] link-down");
		}
		[self rebuildStatusMenu];
	}
	if (nowConnected && !_disconnecting) {
		NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
		if (now - _lastSignalQueryAt >= 2.0) {
			AthControl::Response info{};
			if (![self call:AthControl::Info request:nullptr response:&info] && info.length >= 16)
				_signalDbm = (int32_t)readLE32(info.data + 12);
			_lastSignalQueryAt = now;
		}
	}
	if (status.flags & 4) {
		[self saveSuccessfulConnection];
		if (!_didSaveCredentials) {
			_statusHeading.stringValue = L(@"Connected");
			_status.stringValue = L(@"The link is up. macOS is requesting network settings; keep this app open while you use the connection.");
		}
	} else {
		_statusHeading.stringValue = status.flags & 32 ? L(@"Waiting for router") : L(@"Connection progress");
		_status.stringValue = [self connectionProgressForStatus:status];
	}
	[self updateMenuProgress:_status.stringValue];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
	(void)sender;
	return NO;
}
- (void)applicationWillTerminate:(NSNotification*)note {
	(void)note;
	[[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:self];
	[_timer invalidate];
	_supplicant.reset();
	AthSecurity::wipe(_pending, sizeof(_pending));
	[self clearRekeyState];
	[self clearPasswordField];
	[self clearPasswordForSave];
	[self clearPendingSwitchPassword];
	[self clearPendingConnectPassword];
	if (_driver)
		IOServiceClose(_driver);
	if (_statusItem)
		[[NSStatusBar systemStatusBar] removeStatusItem:_statusItem];
}
@end
int main(int argc, const char** argv) {
	(void)argc;
	(void)argv;
	@autoreleasepool {
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		Controller* c = [Controller new];
		NSApp.delegate = c;
		[NSApp run];
	}
	return 0;
}
