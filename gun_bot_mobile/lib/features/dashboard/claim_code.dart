import 'dart:convert';

/// `common.schema.json#/$defs/robot_id`.
final robotIdPattern = RegExp(
  r'^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$',
);

String? validateRobotId(String? v) => robotIdPattern.hasMatch(v?.trim() ?? '')
    ? null
    : 'Not a valid robot ID (lowercase UUID)';

/// OpenAPI `/turrets/claim`: claim_code is 8–64 characters.
String? validateClaimCode(String? v) {
  final n = v?.trim().length ?? 0;
  return n >= 8 && n <= 64 ? null : 'Claim code must be 8–64 characters';
}

class ClaimCode {
  const ClaimCode(this.robotId, this.claimCode);

  final String robotId;
  final String claimCode;

  /// The QR printed on the robot: `{"robot_id": "...", "claim_code": "..."}`
  /// (INFRASTRUCTURE.md sequence). Returns null for anything else.
  static ClaimCode? parseQr(String raw) {
    try {
      final json = jsonDecode(raw);
      if (json is! Map) return null;
      final id = json['robot_id'];
      final code = json['claim_code'];
      if (id is! String || code is! String) return null;
      if (validateRobotId(id) != null || validateClaimCode(code) != null) {
        return null;
      }
      return ClaimCode(id, code);
    } on FormatException {
      return null;
    }
  }
}
