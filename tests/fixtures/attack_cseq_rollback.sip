INVITE sip:bob@core.example SIP/2.0
Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bKfix-seq-1
Max-Forwards: 70
From: <sip:alice@example.com>;tag=rollback-tag
To: <sip:bob@core.example>
Call-ID: fixture-rollback-dialog
CSeq: 2 INVITE
Contact: <sip:alice@example.com:5060>
Content-Length: 0

INVITE sip:bob@core.example SIP/2.0
Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bKfix-seq-2
Max-Forwards: 70
From: <sip:alice@example.com>;tag=rollback-tag
To: <sip:bob@core.example>
Call-ID: fixture-rollback-dialog
CSeq: 3 INVITE
Contact: <sip:alice@example.com:5060>
Content-Length: 0

INVITE sip:bob@core.example SIP/2.0
Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bKfix-seq-3
Max-Forwards: 70
From: <sip:alice@example.com>;tag=rollback-tag
To: <sip:bob@core.example>
Call-ID: fixture-rollback-dialog
CSeq: 1 INVITE
Contact: <sip:alice@example.com:5060>
Content-Length: 0

