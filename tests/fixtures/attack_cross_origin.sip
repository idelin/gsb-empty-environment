INVITE sip:bob@core.example SIP/2.0
Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bKfix-xorigin-1
Max-Forwards: 70
From: <sip:alice@example.com>;tag=xorigin-tag
To: <sip:bob@core.example>
Call-ID: fixture-xorigin@example
CSeq: 1 INVITE
Contact: <sip:redirect@evil.attacker.example:5060>
Record-Route: <sip:proxy.evil.attacker.example;lr>
Content-Length: 0

