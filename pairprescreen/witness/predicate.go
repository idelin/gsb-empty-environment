package witness

import (
	"fmt"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
)

type trilean int

const (
	unknown trilean = iota
	falseValue
	trueValue
)

func validatePredicate(pred pairprescreen.Pred) error {
	switch node := pred.(type) {
	case nil:
		return fmt.Errorf("nil predicate")
	case pairprescreen.And:
		return validateAll(node.Items)
	case pairprescreen.Or:
		return validateAll(node.Items)
	case pairprescreen.Not:
		return validatePredicate(node.Inner)
	case pairprescreen.Equal:
		if err := validateOperand(node.Left); err != nil {
			return err
		}
		return validateOperand(node.Right)
	case pairprescreen.LessThan:
		if err := validateOperand(node.Left); err != nil {
			return err
		}
		return validateOperand(node.Right)
	case pairprescreen.IsNull:
		return validateOperand(node.Operand)
	default:
		return fmt.Errorf("unsupported predicate type %T", pred)
	}
}

func validateAll(items []pairprescreen.Pred) error {
	if len(items) == 0 {
		return fmt.Errorf("empty boolean predicate")
	}
	for _, item := range items {
		if err := validatePredicate(item); err != nil {
			return err
		}
	}
	return nil
}

func validateOperand(operand pairprescreen.Operand) error {
	switch node := operand.(type) {
	case nil:
		return fmt.Errorf("nil operand")
	case pairprescreen.ColumnRef:
		if node.Index < 0 || node.Index > 1 {
			return fmt.Errorf("column index outside [0,1]")
		}
	case pairprescreen.Constant:
	default:
		return fmt.Errorf("unsupported operand type %T", operand)
	}
	return nil
}

func truth(pred pairprescreen.Pred, left, right pairprescreen.NullInt64) bool {
	return evaluate(pred, left, right) == trueValue
}

func evaluate(pred pairprescreen.Pred, left, right pairprescreen.NullInt64) trilean {
	switch node := pred.(type) {
	case pairprescreen.And:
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
	case pairprescreen.Or:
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
	case pairprescreen.Not:
		value := evaluate(node.Inner, left, right)
		if value == trueValue {
			return falseValue
		}
		if value == falseValue {
			return trueValue
		}
		return unknown
	case pairprescreen.Equal:
		return compare(node.Left, node.Right, left, right, true)
	case pairprescreen.LessThan:
		return compare(node.Left, node.Right, left, right, false)
	case pairprescreen.IsNull:
		if operandValue(node.Operand, left, right).Valid {
			return falseValue
		}
		return trueValue
	default:
		return unknown
	}
}

func compare(leftOperand, rightOperand pairprescreen.Operand, left, right pairprescreen.NullInt64, equality bool) trilean {
	leftValue := operandValue(leftOperand, left, right)
	rightValue := operandValue(rightOperand, left, right)
	if !leftValue.Valid || !rightValue.Valid {
		return unknown
	}
	if equality {
		if leftValue.Value == rightValue.Value {
			return trueValue
		}
		return falseValue
	}
	if leftValue.Value < rightValue.Value {
		return trueValue
	}
	return falseValue
}

func operandValue(operand pairprescreen.Operand, left, right pairprescreen.NullInt64) pairprescreen.NullInt64 {
	switch node := operand.(type) {
	case pairprescreen.ColumnRef:
		if node.Index == 0 {
			return left
		}
		return right
	case pairprescreen.Constant:
		return node.Value
	default:
		return pairprescreen.NullInt64{}
	}
}
