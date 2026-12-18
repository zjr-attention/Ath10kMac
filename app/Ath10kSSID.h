#pragma once
#import <Foundation/Foundation.h>
#import <Security/Security.h>

// SSIDs are byte strings. Decode only for display or legacy Keychain lookup.
static inline NSData* SSIDFromProfile(id value) {
	NSData* data = nil;
	if ([value isKindOfClass:NSData.class])
		data = value;
	else if ([value isKindOfClass:NSString.class])
		data = [value dataUsingEncoding:NSUTF8StringEncoding];
	return data.length && data.length <= 32 ? [data copy] : nil;
}
static inline NSString* SSIDHex(NSData* ssid) {
	const uint8_t* bytes = (const uint8_t*)ssid.bytes;
	NSMutableString* hex = [NSMutableString stringWithCapacity:ssid.length * 2];
	for (NSUInteger i = 0; i < ssid.length; ++i)
		[hex appendFormat:@"%02x", (unsigned)bytes[i]];
	return hex;
}
static inline NSString* SSIDLegacyString(NSData* ssid) {
	NSString* decoded = [[NSString alloc] initWithData:ssid encoding:NSUTF8StringEncoding];
	return [[decoded dataUsingEncoding:NSUTF8StringEncoding] isEqualToData:ssid] ? decoded : nil;
}
static inline NSString* SSIDDisplay(NSData* ssid) {
	if (!ssid.length)
		return nil;
	NSString* decoded = SSIDLegacyString(ssid);
	return decoded.length ? decoded : [NSString stringWithFormat:@"SSID 0x%@", SSIDHex(ssid)];
}
static NSString* const SSIDKeychainService = @"io.github.zjrfork.ath10kconnectivity";
static NSString* const SSIDKeychainBinaryService = @"io.github.zjrfork.ath10kconnectivity.BinarySSID";
// R43: keep reading the upstream/fork-shared entries so changing the bundle ID
// does not erase saved networks. Writes always target the new service.
static NSString* const SSIDLegacyKeychainService = @"br.com.jonasw8.Ath10kConnectivity";
static NSString* const SSIDLegacyKeychainBinaryService = @"br.com.jonasw8.Ath10kConnectivity.BinarySSID";
// 数据保护钥匙串（kSecUseDataProtectionKeychain）的条目不绑定到 ad-hoc 签名
// 的 cdhash，重建 App 后不会反复弹授权；文件型（legacy）钥匙串则相反。
// 读取顺序优先当前服务的 data protection，再兼容旧服务与文件型条目；下次成功
// 保存时迁移到当前服务。ad-hoc 环境若返回 errSecMissingEntitlement，则写回当前
// 服务的文件型钥匙串，仍不与上游服务混用。
static inline NSDictionary* SSIDKeychainBaseQueryForServices(NSData* ssid, NSString* service, NSString* binaryService, BOOL dataProtection) {
	NSString* decoded = SSIDLegacyString(ssid);
	// Preserve existing UTF-8 accounts; binary accounts use a separate service
	// so a literal textual SSID cannot collide with a hex-encoded binary SSID.
	NSMutableDictionary* query = [@{(__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
					(__bridge id)kSecAttrService : decoded ? service : binaryService,
					(__bridge id)kSecAttrAccount : decoded ?: SSIDHex(ssid)} mutableCopy];
	if (dataProtection)
		query[(__bridge id)kSecUseDataProtectionKeychain] = @YES;
	return query;
}
static inline NSDictionary* SSIDKeychainBaseQuery(NSData* ssid, BOOL dataProtection) {
	return SSIDKeychainBaseQueryForServices(ssid, SSIDKeychainService, SSIDKeychainBinaryService, dataProtection);
}
// 新写入（以及删除、更新）目标：数据保护钥匙串。
static inline NSDictionary* SSIDKeychainQuery(NSData* ssid) { return SSIDKeychainBaseQuery(ssid, YES); }
// 当前服务在 ad-hoc/无 entitlement 环境下的文件型回退。
static inline NSDictionary* SSIDKeychainFallbackQuery(NSData* ssid) { return SSIDKeychainBaseQuery(ssid, NO); }
// 上一版 App 写入的旧服务 data-protection 条目。
static inline NSDictionary* SSIDPreviousKeychainQuery(NSData* ssid) {
	return SSIDKeychainBaseQueryForServices(ssid, SSIDLegacyKeychainService, SSIDLegacyKeychainBinaryService, YES);
}
// 旧服务的文件型钥匙串查询，只用于读取迁移前的条目与清理。
static inline NSDictionary* SSIDLegacyKeychainQuery(NSData* ssid) {
	return SSIDKeychainBaseQueryForServices(ssid, SSIDLegacyKeychainService, SSIDLegacyKeychainBinaryService, NO);
}
static inline NSArray<NSDictionary*>* SSIDKeychainReadQueries(NSData* ssid) {
	return @[ SSIDKeychainQuery(ssid), SSIDPreviousKeychainQuery(ssid), SSIDKeychainFallbackQuery(ssid), SSIDLegacyKeychainQuery(ssid) ];
}
// 当前服务写入成功后删除的旧命名空间/回退条目。
static inline NSArray<NSDictionary*>* SSIDKeychainMigrationQueries(NSData* ssid) {
	return @[ SSIDPreviousKeychainQuery(ssid), SSIDKeychainFallbackQuery(ssid), SSIDLegacyKeychainQuery(ssid) ];
}
static inline BOOL SSIDDeletionSucceeded(OSStatus status) { return status == errSecSuccess || status == errSecItemNotFound; }

// Read both old string profiles and byte profiles without changing priority.
static inline NSArray<NSData*>* SSIDProfiles(NSArray* stored, id legacy) {
	NSMutableArray<NSData*>* profiles = [NSMutableArray array];
	for (id value in stored) {
		NSData* ssid = SSIDFromProfile(value);
		if (ssid && ![profiles containsObject:ssid])
			[profiles addObject:ssid];
	}
	if (!stored.count) {
		NSData* ssid = SSIDFromProfile(legacy);
		if (ssid)
			[profiles addObject:ssid];
	}
	return profiles;
}
// Keep the legacy property-list representation for round-trippable UTF-8.
static inline id SSIDProfileStorageValue(NSData* ssid) {
	NSString* decoded = SSIDLegacyString(ssid);
	return decoded ? (id)decoded : (id)ssid;
}
static inline NSArray<NSData*>* SSIDProfilesAfterDeletion(NSArray<NSData*>* profiles, OSStatus (^deletePassword)(NSData*)) {
	NSMutableArray<NSData*>* retained = [NSMutableArray array];
	for (NSData* ssid in profiles)
		if (!SSIDDeletionSucceeded(deletePassword(ssid)))
			[retained addObject:ssid];
	return retained;
}

// A single versioned property-list record per raw SSID. Legacy credentials
// remain in their existing Keychain namespace; legacy identity is unknown.
static inline NSArray<NSDictionary*>* SSIDVersionedProfiles(id stored, NSArray* legacy, id last) {
	NSMutableArray<NSDictionary*>* profiles = [NSMutableArray array];
	NSMutableSet<NSData*>* seen = [NSMutableSet set];
	if (stored) {
		if (![stored isKindOfClass:NSArray.class])
			return profiles;
		for (id value in (NSArray*)stored) {
			if (![value isKindOfClass:NSDictionary.class])
				continue;
			NSDictionary* record = value;
			NSData* ssid = SSIDFromProfile(record[@"ssid"]);
			if (!ssid || [seen containsObject:ssid])
				continue;
			NSNumber* version = [record[@"version"] isKindOfClass:NSNumber.class] ? record[@"version"] : nil;
			NSNumber* security = [record[@"security"] isKindOfClass:NSNumber.class] ? record[@"security"] : nil;
			NSUInteger type = security.unsignedIntegerValue;
			if (![version isEqualToNumber:@1] || ![security isEqualToNumber:@(type)] || type > 3)
				type = 0;
			[profiles addObject:@{@"version" : @1,
								  @"ssid" : ssid,
								  @"security" : @(type)}];
			[seen addObject:ssid];
		}
	} else
		for (NSData* ssid in SSIDProfiles(legacy, last))
			[profiles addObject:@{@"version" : @1,
								  @"ssid" : ssid,
								  @"security" : @0}];
	return profiles;
}
static inline NSUInteger SSIDProfileSecurity(NSArray<NSDictionary*>* profiles, NSData* ssid) {
	for (NSDictionary* p in profiles)
		if ([p[@"ssid"] isEqual:ssid])
			return [p[@"security"] unsignedIntegerValue];
	return 0;
}
static inline NSData* SSIDNetworkIdentity(NSData* ssid, uint8_t security) {
	if (!ssid.length || ssid.length > 32)
		return nil;
	NSMutableData* identity = [NSMutableData dataWithBytes:&security length:1];
	[identity appendData:ssid];
	return [identity copy];
}
