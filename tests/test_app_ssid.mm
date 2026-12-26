#import "../app/Ath10kSSID.h"
#import "../app/Ath10kPassword.h"
#include <cassert>
#include <cstring>
#include <initializer_list>
int main() {
    @autoreleasepool {
	const uint8_t bytes[] = {0xff, 0x00, 0x80};
	NSData* binary = [NSData dataWithBytes:bytes length:sizeof(bytes)];
	NSData* normal = SSIDFromProfile(@"Test network");
	assert([SSIDDisplay(binary) isEqualToString:@"SSID 0xff0080"]);
	assert([SSIDDisplay(normal) isEqualToString:@"Test network"]);
	assert([SSIDFromProfile(binary) isEqualToData:binary]);
	assert(!SSIDFromProfile(@123));
	assert(!SSIDFromProfile([NSData data]));
	assert(!SSIDFromProfile([NSMutableData dataWithLength:33]));
	assert(SSIDFromProfile([NSMutableData dataWithLength:32]));
	assert([SSIDProfiles(nil, @"Test network") isEqualToArray:@[ normal ]]);
	NSArray<NSData*>* profiles = SSIDProfiles(@[ @"Test network", binary, normal, @123 ], nil);
	assert(profiles.count == 2 && [profiles[0] isEqualToData:normal] && [profiles[1] isEqualToData:binary]);
	assert([SSIDProfileStorageValue(normal) isEqual:@"Test network"]);
	assert([SSIDProfileStorageValue(binary) isEqual:binary]);
	assert([SSIDProfiles(@[ SSIDProfileStorageValue(normal), SSIDProfileStorageValue(binary) ], nil) isEqualToArray:profiles]);
	NSArray<NSDictionary*>* legacy = SSIDVersionedProfiles(nil, @[ @"Test network", binary ], nil);
	assert(legacy.count == 2 && SSIDProfileSecurity(legacy, normal) == 0 && SSIDProfileSecurity(legacy, binary) == 0);
	NSArray* typed = SSIDVersionedProfiles(@[ @{@"version" : @1,
						    @"ssid" : normal,
						    @"security" : @2},
						  @{@"version" : @1,
						    @"ssid" : binary,
						    @"security" : @1} ],
					       nil, nil);
	assert(SSIDProfileSecurity(typed, normal) == 2 && SSIDProfileSecurity(typed, binary) == 1);
	assert(![SSIDNetworkIdentity(normal, 1) isEqual:SSIDNetworkIdentity(normal, 2)]);
	assert(![SSIDNetworkIdentity(binary, 2) isEqual:SSIDNetworkIdentity(normal, 2)]);
	assert(SSIDVersionedProfiles(@[], @[ @"Test network" ], nil).count == 0);
	NSArray* invalid = SSIDVersionedProfiles(@[ @{@"version" : @2,
						      @"ssid" : normal,
						      @"security" : @1},
						    @{@"version" : @1,
						      @"ssid" : binary,
						      @"security" : @9} ],
						 nil, nil);
	assert(SSIDProfileSecurity(invalid, normal) == 0 && SSIDProfileSecurity(invalid, binary) == 0);
	NSDictionary *current = SSIDKeychainQuery(normal), *raw = SSIDKeychainQuery(binary), *text = SSIDKeychainQuery(SSIDFromProfile(@"ff0080"));
	assert([current[(__bridge id)kSecAttrService] isEqual:@"com.github.zjr-attention.Ath10kMacApp"]);
	assert([current[(__bridge id)kSecAttrAccount] isEqual:@"Test network"]);
	assert([raw[(__bridge id)kSecAttrAccount] isEqual:@"ff0080"]);
	assert([raw[(__bridge id)kSecAttrService] isEqual:@"com.github.zjr-attention.Ath10kMacApp.BinarySSID"]);
	assert(![raw isEqualToDictionary:text]);
	// 只使用本仓库的服务名：不再读取上游 br.com.jonasw8.* 条目。
	assert([current[(__bridge id)kSecUseDataProtectionKeychain] isEqual:@YES]);
	NSDictionary* fallback = SSIDKeychainFallbackQuery(normal);
	assert(fallback[(__bridge id)kSecUseDataProtectionKeychain] == nil);
	assert([fallback[(__bridge id)kSecAttrService] isEqual:@"com.github.zjr-attention.Ath10kMacApp"]);
	NSArray* reads = SSIDKeychainReadQueries(normal);
	assert(reads.count == 2 && [reads[0] isEqualToDictionary:current] && [reads[1] isEqualToDictionary:fallback]);
	NSArray* migrations = SSIDKeychainMigrationQueries(normal);
	assert(migrations.count == 1 && [migrations[0] isEqualToDictionary:fallback]);
	assert(SSIDDeletionSucceeded(errSecSuccess) && SSIDDeletionSucceeded(errSecItemNotFound));
	assert(!SSIDDeletionSucceeded(errSecAuthFailed) && !SSIDDeletionSucceeded(errSecInteractionNotAllowed));
	NSMutableData* password = AthAppPasswordDataFromString(@"päss1234");
	const uint8_t expectedPassword[] = {'p', 0xc3, 0xa4, 's', 's', '1', '2', '3', '4'};
	assert(password.mutableBytes && password.length == sizeof(expectedPassword));
	assert(!memcmp(password.bytes, expectedPassword, sizeof(expectedPassword)));
	assert(AthAppPasswordLengthValid(password));
	NSMutableData* passwordCopy = AthAppPasswordCopyData(password);
	assert(passwordCopy != password && [passwordCopy isEqualToData:password]);
	AthAppPasswordWipeData(password);
	for (NSUInteger i = 0; i < password.length; ++i)
	    assert(static_cast<const uint8_t*>(password.bytes)[i] == 0);
	assert([passwordCopy isEqualToData:[NSData dataWithBytes:expectedPassword length:sizeof(expectedPassword)]]);
	AthAppPasswordWipeData(passwordCopy);
	assert(!AthAppPasswordLengthValid([NSMutableData dataWithLength:7]));
	assert(AthAppPasswordLengthValid([NSMutableData dataWithLength:8]));
	assert(AthAppPasswordLengthValid([NSMutableData dataWithLength:63]));
	assert(!AthAppPasswordLengthValid([NSMutableData dataWithLength:64]));
	assert(AthAppPasswordDataFromString(@"").length == 0);
	for (OSStatus status : std::initializer_list<OSStatus>{errSecSuccess, errSecItemNotFound, errSecAuthFailed, errSecInteractionNotAllowed}) {
	    NSArray* remaining = SSIDProfilesAfterDeletion(profiles, ^OSStatus(NSData* ssid) {
	      return [ssid isEqualToData:binary] ? status : errSecSuccess;
	    });
	    assert(remaining.count == (SSIDDeletionSucceeded(status) ? 0u : 1u));
	    if (remaining.count)
		assert([remaining.firstObject isEqualToData:binary]);
	}
    }
    return 0;
}
