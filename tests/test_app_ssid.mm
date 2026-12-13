#import "../app/Ath10kSSID.h"
#include <cassert>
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
	NSDictionary *old = SSIDKeychainQuery(normal), *raw = SSIDKeychainQuery(binary), *text = SSIDKeychainQuery(SSIDFromProfile(@"ff0080"));
	assert([old[(__bridge id)kSecAttrService] isEqual:@"br.com.jonasw8.Ath10kConnectivity"]);
	assert([old[(__bridge id)kSecAttrAccount] isEqual:@"Test network"]);
	assert([raw[(__bridge id)kSecAttrAccount] isEqual:@"ff0080"]);
	assert(![raw isEqualToDictionary:text]);
	assert(SSIDDeletionSucceeded(errSecSuccess) && SSIDDeletionSucceeded(errSecItemNotFound));
	assert(!SSIDDeletionSucceeded(errSecAuthFailed) && !SSIDDeletionSucceeded(errSecInteractionNotAllowed));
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
