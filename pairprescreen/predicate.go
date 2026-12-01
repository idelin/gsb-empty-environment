package pairprescreen

import "fmt"

type trilean int

const (
	unknown trilean = iota
	falseValue
	trueValue
)

func validatePredicate(p Pred) error {
	switch node := p.(type) {
	case nil:
		return fmt.Errorf("nil predicate")
	case And:
		if len(node.Items) == 0 {
			return fmt.Errorf("AND has no items")
		}
		for _, item := range node.Items {
			if err := validatePredicate(item); err != nil {
				return err
			}
		}
	case Or:
		if len(node.Items) == 0 {
			return fmt.Errorf("OR has no items")
		}
		for _, item := range node.Items {
			if err := validatePredicate(item); err != nil {
				return err
			}
		}
	case Not:
		if node.Inner == nil {
			return fmt.Errorf("NOT has nil inner predicate")
		}
		return validatePredicate(node.Inner)
	case Equal:
		if err := validateOperand(node.Left); err != nil {
			return err
		}
		return validateOperand(node.Right)
	case LessThan:
		if err := validateOperand(node.Left); err != nil {
			return err
		}
		return validateOperand(node.Right)
	case IsNull:
		return validateOperand(node.Operand)
	default:
		return fmt.Errorf("unsupported predicate type %T", p)
	}
	return nil
}

func validateOperand(operand Operand) error {
	switch node := operand.(type) {
	case nil:
		return fmt.Errorf("nil operand")
	case ColumnRef:
		if node.Index != 0 && node.Index != 1 {
			return fmt.Errorf("column index %d is outside [0,1]", node.Index)
		}
	case Constant:
	default:
		return fmt.Errorf("unsupported operand type %T", operand)
	}
	return nil
}

func evaluatesTrue(p Pred, left NullInt64, right NullInt64) bool {
	return evaluate(p, left, right) == trueValue
}

func evaluate(p Pred, left NullInt64, right NullInt64) trilean {
	switch node := p.(type) {
	case And:
		result := trueValue
		for _, item := range node.Items {
			value := evaluate(item, left, right)
			if value == falseValue {
				return falseValue
			}
			if value == unknown {
				result = unknown
			}
		}
		return result
	case Or:
		result := falseValue
		for _, item := range node.Items {
			value := evaluate(item, left, right)
			if value == trueValue {
				return trueValue
			}
			if value == unknown {
				result = unknown
			}
		}
		return result
	case Not:
		value := evaluate(node.Inner, left, right)
		if value == trueValue {
			return falseValue
		}
		if value == falseValue {
			return trueValue
		}
		return unknown
	case Equal:
		return compare(node.Left, node.Right, left, right, equalOp)
	case LessThan:
		return compare(node.Left, node.Right, left, right, lessOp)
	case IsNull:
		if operandValue(node.Operand, left, right).Valid {
			return falseValue
		}
		return trueValue
	default:
		return unknown
	}
}

type compareOperation int

const (
	equalOp compareOperation = iota
	lessOp
)

func compare(leftOperand, rightOperand Operand, left, right NullInt64, op compareOperation) trilean {
	leftValue := operandValue(leftOperand, left, right)
	rightValue := operandValue(rightOperand, left, right)
	if !leftValue.Valid || !rightValue.Valid {
		return unknown
	}
	switch op {
	case equalOp:
		if leftValue.Value == rightValue.Value {
			return trueValue
		}
	case lessOp:
		if leftValue.Value < rightValue.Value {
			return trueValue
		}
	}
	return falseValue
}

func operandValue(operand Operand, left, right NullInt64) NullInt64 {
	switch node := operand.(type) {
	case ColumnRef:
		if node.Index == 0 {
			return left
		}
		return right
	case Constant:
		return node.Value
	default:
		return NullInt64{}
	}
}
