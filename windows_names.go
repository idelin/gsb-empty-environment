package accesscheck

// Windows SDK-style aliases for the common access-right constants.
const (
	READ_CONTROL    AccessMask = ReadControl
	WRITE_DAC       AccessMask = WriteDAC
	WRITE_OWNER     AccessMask = WriteOwner
	DELETE_RIGHT    AccessMask = Delete
	SYNCHRONIZE     AccessMask = Synchronize
	GENERIC_READ    AccessMask = GenericRead
	GENERIC_WRITE   AccessMask = GenericWrite
	GENERIC_EXECUTE AccessMask = GenericExecute
	GENERIC_ALL     AccessMask = GenericAll
)

// Windows SDK-style aliases for mandatory label policy bits.
const (
	SYSTEM_MANDATORY_LABEL_NO_WRITE_UP   MandatoryPolicy = MandatoryNoWriteUp
	SYSTEM_MANDATORY_LABEL_NO_READ_UP    MandatoryPolicy = MandatoryNoReadUp
	SYSTEM_MANDATORY_LABEL_NO_EXECUTE_UP MandatoryPolicy = MandatoryNoExecuteUp
)
