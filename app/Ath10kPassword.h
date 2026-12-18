#pragma once
#import <Foundation/Foundation.h>
#include "../src/shared/Ath10kSecurity.hpp"

// Keep WPA2 passphrases in mutable, explicitly wiped storage. Converting from
// NSSecureTextField happens only at the point of use; no NSString/NSData copy
// is retained by the controller.
static inline NSMutableData* AthAppPasswordDataFromString(NSString* value) {
	if (!value.length)
		return [NSMutableData data];
	const NSUInteger capacity = [value maximumLengthOfBytesUsingEncoding:NSUTF8StringEncoding];
	if (!capacity)
		return nil;
	NSMutableData* data = [NSMutableData dataWithLength:capacity];
	NSUInteger used = 0;
	NSRange remaining = NSMakeRange(0, value.length);
	BOOL ok = [value getBytes:data.mutableBytes
			  maxLength:capacity
			   usedLength:&used
			     encoding:NSUTF8StringEncoding
			      options:0
				range:NSMakeRange(0, value.length)
		 remainingRange:&remaining];
	if (!ok || used > capacity) {
		AthSecurity::wipe(data.mutableBytes, capacity);
		data.length = 0;
		return nil;
	}
	if (used < capacity)
		AthSecurity::wipe(static_cast<uint8_t*>(data.mutableBytes) + used, capacity - used);
	data.length = used;
	return data;
}

static inline NSMutableData* AthAppPasswordCopyData(NSData* source) {
	if (!source.length)
		return [NSMutableData data];
	NSMutableData* copy = [NSMutableData dataWithLength:source.length];
	memcpy(copy.mutableBytes, source.bytes, source.length);
	return copy;
}

static inline BOOL AthAppPasswordLengthValid(NSData* data) {
	return data.length >= 8 && data.length <= 63;
}

static inline void AthAppPasswordWipeData(NSMutableData* data) {
	if (data.length)
		AthSecurity::wipe(data.mutableBytes, data.length);
}
